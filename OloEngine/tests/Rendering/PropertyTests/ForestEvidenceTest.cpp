// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "../../TestOptions.h"
#include "OloEngine/Core/DebugLevers.h"
#include "../../TestTempDir.h"
#include "OloEngine/Core/Environment.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "MountainEvidence.h"
#include "StrategyCameraSequence.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/Debug/RenderGraphDebugRuntime.h"
#include "OloEngine/Renderer/Debug/RenderGraphPassSnapshot.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainStreamer.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Impostor/ImpostorBudget.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "TestPaths.h"

#include <glad/gl.h>
#include <yaml-cpp/yaml.h>

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanStorageBuffer.h"
#endif

#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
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

        struct FrameCullCheckResult
        {
            bool AllExpectedSlotsActive = true;
            bool ReadbackSucceeded = true;
            bool Dropped = false;
            u32 MainSubmitted = 0u;
            u32 ShadowSubmitted = 0u;
        };

        template<typename IsActiveFn, typename ReadbackFn, typename CapacityFn>
        [[nodiscard]] FrameCullCheckResult VerifyCutFrameCullViews(
            u32 expectedShadowSlots, IsActiveFn&& isViewActive, ReadbackFn&& readbackCull, CapacityFn&& getCapacity)
        {
            FrameCullCheckResult result;
            const u32 clampedShadowSlots = std::min(expectedShadowSlots, FoliageGPUCuller::kMaxShadowViews);
            for (u32 slot = 0u; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
            {
                const bool isMain = slot == static_cast<u32>(FoliageGPUCuller::ViewSlot::Main);
                const bool expectedActive = isMain || slot <= clampedShadowSlots;
                if (!isViewActive(slot))
                {
                    if (expectedActive)
                    {
                        result.AllExpectedSlotsActive = false;
                        if (isMain)
                            ADD_FAILURE() << "main cull absent";
                        else
                            ADD_FAILURE() << "expected CSM shadow cull slot " << slot << " absent";
                    }
                    continue;
                }
                FoliageGPUCuller::Readback view{};
                if (!readbackCull(static_cast<FoliageGPUCuller::ViewSlot>(slot), view))
                {
                    result.ReadbackSucceeded = false;
                    ADD_FAILURE() << "ReadbackCull failed for slot " << slot;
                    continue;
                }
                result.Dropped |= view.Wanted > getCapacity(slot) || view.Demand > 0u;
                (isMain ? result.MainSubmitted : result.ShadowSubmitted) += view.PlantsVisible;
            }
            return result;
        }

        // The CSM shadow cull slots the last frame left this foliage in, for
        // VerifyCutFrameCullViews. Uncached, one per cascade. With the static
        // cascade cache (#2091) a cached cascade whose texel is at least the
        // plants' declared displacement keeps them in its static layer, and
        // the frame's last region (the moving casters, whose culls are the
        // ones left in the slots) culls none for it. That holds from some
        // cascade on, as the texel grows with the index, so the cascades that
        // cull them are cascades 0..n-1, at slots 0..n-1 of that region; the
        // forest's bounds reach every cascade, so none of them is dropped from
        // it, except a far cascade held by FarCascadeUpdatePeriod. A frame
        // whose static layers could not be allocated drew every cascade
        // uncached though the mask names them. The rule is ShadowRenderPass's,
        // restated from public state and the frame's cache stats.
        [[nodiscard]] u32 FoliageShadowCullSlots(const FoliageRenderer& renderer)
        {
            const CascadeShadowCache::Stats stats = Renderer3D::GetCascadeCacheStats();
            if (stats.CachedCascades == 0u)
                return ShadowMap::MAX_CSM_CASCADES;
            const ShadowMap& shadowMap = Renderer3D::GetShadowMap();
            const u32 cachedMask = shadowMap.GetCachedCascadeMask();
            const f32 displacement = renderer.GetShadowMaximumDisplacement();
            u32 slots = 0u;
            for (u32 cascade = 0u; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
            {
                const f32 texel = shadowMap.GetCascadeTexelWorldSize(cascade);
                if ((cachedMask & (1u << cascade)) != 0u && texel > 0.0f && texel >= displacement)
                    break;
                ++slots;
            }
            return stats.Held != 0u ? std::min(slots, ShadowMap::MAX_CSM_CASCADES - 1u) : slots;
        }

        // The static cascade cache (#2091) off for a scope, restored after.
        struct ScopedUncachedCascades
        {
            Levers::Tristate Was = Levers::CsmStaticCache();
            ScopedUncachedCascades()
            {
                Levers::SetCsmStaticCache(Levers::Tristate::Off);
            }
            ~ScopedUncachedCascades()
            {
                Levers::SetCsmStaticCache(Was);
            }
            ScopedUncachedCascades(const ScopedUncachedCascades&) = delete;
            ScopedUncachedCascades& operator=(const ScopedUncachedCascades&) = delete;
            ScopedUncachedCascades(ScopedUncachedCascades&&) = delete;
            ScopedUncachedCascades& operator=(ScopedUncachedCascades&&) = delete;
        };

        struct SavedTileCanopy
        {
            i32 GridX = 0;
            i32 GridZ = 0;
            Ref<TerrainData> Terrain;
            Ref<Texture2D> Canopy;
        };

        [[nodiscard]] std::vector<SavedTileCanopy> SnapshotTileCanopies(
            const TArray<Ref<TerrainTile>>& tiles, const ForestCanopy& canopy)
        {
            std::vector<SavedTileCanopy> snapshot;
            snapshot.reserve(static_cast<sizet>(tiles.Num()));
            for (const auto& tile : tiles)
            {
                Ref<TerrainData> data = tile ? tile->GetTerrainData() : nullptr;
                snapshot.push_back(SavedTileCanopy{
                    .GridX = tile ? tile->GridX : 0,
                    .GridZ = tile ? tile->GridZ : 0,
                    .Terrain = data,
                    .Canopy = data ? canopy.Find(data.get()) : nullptr,
                });
            }
            return snapshot;
        }

        template<typename FindCanopyFn>
        [[nodiscard]] bool VerifyTileCanopiesRetainedWithLookup(
            const std::vector<SavedTileCanopy>& expected, FindCanopyFn&& findCanopy)
        {
            if (expected.empty())
            {
                ADD_FAILURE() << "Expected tile canopy snapshot is empty";
                return false;
            }
            bool allRetained = true;
            for (sizet i = 0; i < expected.size(); ++i)
            {
                const auto& saved = expected[i];
                if (!saved.Terrain || !saved.Canopy)
                {
                    ADD_FAILURE() << "Tile (" << saved.GridX << ", " << saved.GridZ << ") at index " << i
                                  << " had no canopy before interior cut";
                    allRetained = false;
                    continue;
                }
                const auto current = findCanopy(saved.Terrain.get());
                if (!current)
                {
                    ADD_FAILURE() << "Tile (" << saved.GridX << ", " << saved.GridZ << ") at index " << i
                                  << " canopy was evicted after interior cut";
                    allRetained = false;
                }
                else if (current != saved.Canopy)
                {
                    ADD_FAILURE() << "Tile (" << saved.GridX << ", " << saved.GridZ << ") at index " << i
                                  << " canopy texture was replaced after interior cut";
                    allRetained = false;
                }
            }
            return allRetained;
        }

        [[nodiscard]] bool VerifyTileCanopiesRetained(
            const std::vector<SavedTileCanopy>& expected, const ForestCanopy& canopy)
        {
            return VerifyTileCanopiesRetainedWithLookup(
                expected, [&](const TerrainData* terrain)
                { return canopy.Find(terrain); });
        }

        struct SavedForestInstance
        {
            FoliagePlacementKey PlacementKey;
            FoliageInstanceId OriginalId = kInvalidFoliageInstanceId;
            glm::vec3 Position{ 0.0f };
            bool InsideCut = false;
        };

        [[nodiscard]] bool PlacementKeyLess(const FoliagePlacementKey& a, const FoliagePlacementKey& b) noexcept
        {
            if (a.m_LayerKey != b.m_LayerKey)
                return a.m_LayerKey < b.m_LayerKey;
            if (a.m_PlacementSignature != b.m_PlacementSignature)
                return a.m_PlacementSignature < b.m_PlacementSignature;
            if (a.m_CellX != b.m_CellX)
                return a.m_CellX < b.m_CellX;
            return a.m_CellZ < b.m_CellZ;
        }

        [[nodiscard]] std::vector<SavedForestInstance> SnapshotForestInstances(
            const TArray<FoliageInstanceRecord>& records, std::span<const ForestCorridor> cuts)
        {
            std::vector<SavedForestInstance> snapshot;
            snapshot.reserve(static_cast<sizet>(records.Num()));
            for (const auto& record : records)
            {
                snapshot.push_back(SavedForestInstance{
                    .PlacementKey = record.m_Key,
                    .OriginalId = record.m_Id,
                    .Position = record.m_Position,
                    .InsideCut = IsForestCleared(cuts, { record.m_Position.x, record.m_Position.z }),
                });
            }
            std::sort(snapshot.begin(), snapshot.end(), [](const SavedForestInstance& a, const SavedForestInstance& b)
                      { return PlacementKeyLess(a.PlacementKey, b.PlacementKey); });
            return snapshot;
        }

        [[nodiscard]] bool VerifyForestUndoRestoresInstances(
            const std::vector<SavedForestInstance>& expected, const TArray<FoliageInstanceRecord>& actualRecords)
        {
            if (static_cast<sizet>(actualRecords.Num()) != expected.size())
            {
                ADD_FAILURE() << "Restored instance count mismatch: expected " << expected.size() << ", got "
                              << actualRecords.Num();
                return false;
            }

            std::vector<const FoliageInstanceRecord*> actual;
            actual.reserve(static_cast<sizet>(actualRecords.Num()));
            for (const auto& record : actualRecords)
                actual.push_back(&record);
            std::sort(actual.begin(), actual.end(), [](const FoliageInstanceRecord* a, const FoliageInstanceRecord* b)
                      { return PlacementKeyLess(a->m_Key, b->m_Key); });

            std::unordered_set<FoliageInstanceId> preCutIds;
            preCutIds.reserve(expected.size());
            for (const auto& saved : expected)
                preCutIds.insert(saved.OriginalId);

            std::unordered_set<FoliageInstanceId> seenRestoredIds;
            seenRestoredIds.reserve(expected.size());

            for (sizet i = 0; i < expected.size(); ++i)
            {
                const auto& saved = expected[i];
                const auto& restored = *actual[i];
                if (!(restored.m_Key == saved.PlacementKey))
                {
                    ADD_FAILURE() << "Restored instance placement key mismatch at sorted index " << i;
                    return false;
                }
                if (!Math::BitwiseEqual(restored.m_Position, saved.Position))
                {
                    ADD_FAILURE() << "Restored instance position mismatch at sorted index " << i << ": expected ("
                                  << saved.Position.x << ", " << saved.Position.y << ", " << saved.Position.z
                                  << "), got (" << restored.m_Position.x << ", " << restored.m_Position.y << ", "
                                  << restored.m_Position.z << ")";
                    return false;
                }
                if (restored.m_Id == kInvalidFoliageInstanceId)
                {
                    ADD_FAILURE() << "Restored instance has invalid id at sorted index " << i;
                    return false;
                }
                if (!saved.InsideCut && restored.m_Id != saved.OriginalId)
                {
                    ADD_FAILURE() << "Untouched instance outside cleared corridor lost its id at sorted index " << i
                                  << ": expected " << saved.OriginalId << ", got " << restored.m_Id;
                    return false;
                }
                if (saved.InsideCut && preCutIds.contains(restored.m_Id))
                {
                    ADD_FAILURE() << "Restored instance inside cleared corridor reused pre-cut id " << restored.m_Id
                                  << " at sorted index " << i;
                    return false;
                }
                if (!seenRestoredIds.insert(restored.m_Id).second)
                {
                    ADD_FAILURE() << "Restored instances share duplicate id " << restored.m_Id
                                  << " at sorted index " << i;
                    return false;
                }
            }
            return true;
        }

        void RunForestUndoInstanceVerificationAndNegativeControls(
            const std::vector<SavedForestInstance>& savedInstances,
            const TArray<FoliageInstanceRecord>& restoredRecords,
            std::span<const ForestCorridor> cuts,
            bool* outRanNegativeControls = nullptr)
        {
            if (outRanNegativeControls)
                *outRanNegativeControls = false;
            ASSERT_TRUE(VerifyForestUndoRestoresInstances(savedInstances, restoredRecords));
            if (outRanNegativeControls)
                *outRanNegativeControls = true;

            // Negative controls: same instance count with moved position, changed placement key,
            // churned survivor ID, swapped retired corridor IDs, invalid restored ID, or duplicate
            // restored ID must all fail verification.
            TArray<FoliageInstanceRecord> shifted = restoredRecords;
            shifted[0].m_Position.x += 1.0f;
            bool verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, shifted), "position mismatch");
            EXPECT_FALSE(verified);

            TArray<FoliageInstanceRecord> rekeyed = restoredRecords;
            rekeyed[0].m_Key.m_CellX += 100000u;
            verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, rekeyed), "placement key mismatch");
            EXPECT_FALSE(verified);

            TArray<FoliageInstanceRecord> churnedSurvivor = restoredRecords;
            for (auto& record : churnedSurvivor)
            {
                if (!IsForestCleared(cuts, { record.m_Position.x, record.m_Position.z }))
                {
                    record.m_Id += 999999u;
                    break;
                }
            }
            verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, churnedSurvivor),
                                    "lost its id");
            EXPECT_FALSE(verified);

            std::vector<i32> insideIndices;
            for (i32 i = 0; i < restoredRecords.Num(); ++i)
            {
                if (IsForestCleared(cuts, { restoredRecords[i].m_Position.x, restoredRecords[i].m_Position.z }))
                    insideIndices.push_back(i);
            }
            ASSERT_GE(insideIndices.size(), 2u);

            auto findSavedOriginalId = [&](const FoliagePlacementKey& key) -> std::optional<FoliageInstanceId>
            {
                for (const auto& saved : savedInstances)
                {
                    if (saved.PlacementKey == key)
                        return saved.OriginalId;
                }
                return std::nullopt;
            };
            const auto firstRetiredId = findSavedOriginalId(restoredRecords[insideIndices[0]].m_Key);
            const auto secondRetiredId = findSavedOriginalId(restoredRecords[insideIndices[1]].m_Key);
            ASSERT_TRUE(firstRetiredId.has_value());
            ASSERT_TRUE(secondRetiredId.has_value());
            ASSERT_NE(*firstRetiredId, *secondRetiredId);

            TArray<FoliageInstanceRecord> swappedRetired = restoredRecords;
            swappedRetired[insideIndices[0]].m_Id = *secondRetiredId;
            swappedRetired[insideIndices[1]].m_Id = *firstRetiredId;
            verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, swappedRetired),
                                    "reused pre-cut id");
            EXPECT_FALSE(verified);

            TArray<FoliageInstanceRecord> invalidRestored = restoredRecords;
            invalidRestored[insideIndices[0]].m_Id = kInvalidFoliageInstanceId;
            verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, invalidRestored),
                                    "invalid id");
            EXPECT_FALSE(verified);

            TArray<FoliageInstanceRecord> duplicateFresh = restoredRecords;
            duplicateFresh[insideIndices[1]].m_Id = duplicateFresh[insideIndices[0]].m_Id;
            verified = true;
            EXPECT_NONFATAL_FAILURE(verified = VerifyForestUndoRestoresInstances(savedInstances, duplicateFresh),
                                    "duplicate id");
            EXPECT_FALSE(verified);
        }

        [[nodiscard]] bool VerifyCanopyCorridorRestored(
            const Ref<Texture2D>& before, const Ref<Texture2D>& cleared, const Ref<Texture2D>& restored,
            glm::vec2 extent, std::span<const ForestCorridor> cuts)
        {
            if (!before || !cleared || !restored)
            {
                ADD_FAILURE() << "Canopy texture pointer is null during undo verification";
                return false;
            }
            if (cleared == before || restored == cleared)
            {
                ADD_FAILURE() << "Canopy texture identity did not advance across cut and undo";
                return false;
            }
            const u32 width = before->GetWidth();
            const u32 height = before->GetHeight();
            if (width == 0u || height == 0u || cleared->GetWidth() != width || cleared->GetHeight() != height ||
                restored->GetWidth() != width || restored->GetHeight() != height)
            {
                ADD_FAILURE() << "Canopy texture dimensions mismatch across cut and undo";
                return false;
            }

            TArray64<u8> beforePixels;
            TArray64<u8> clearedPixels;
            TArray64<u8> restoredPixels;
            if (!before->GetData(beforePixels) || !cleared->GetData(clearedPixels) || !restored->GetData(restoredPixels))
            {
                ADD_FAILURE() << "Texture2D::GetData failed during canopy undo verification";
                return false;
            }
            const u64 requiredBytes = static_cast<u64>(width) * height * 4u;
            if (static_cast<u64>(beforePixels.Num()) < requiredBytes ||
                static_cast<u64>(clearedPixels.Num()) < requiredBytes ||
                static_cast<u64>(restoredPixels.Num()) < requiredBytes)
            {
                ADD_FAILURE() << "Canopy texture readback returned fewer bytes than expected";
                return false;
            }

            const glm::vec2 step = extent / glm::vec2(static_cast<f32>(width), static_cast<f32>(height));
            u64 corridorTexels = 0u;
            u64 forestedBeforeInCorridor = 0u;
            for (const auto& cut : cuts)
            {
                const glm::vec2 loWorld = glm::min(cut.From, cut.To) - 0.5f * cut.Width;
                const glm::vec2 hiWorld = glm::max(cut.From, cut.To) + 0.5f * cut.Width;
                const u32 minX = static_cast<u32>(std::clamp(std::floor(loWorld.x / step.x), 0.0f, static_cast<f32>(width - 1u)));
                const u32 maxX = static_cast<u32>(std::clamp(std::ceil(hiWorld.x / step.x), 0.0f, static_cast<f32>(width - 1u)));
                const u32 minY = static_cast<u32>(std::clamp(std::floor(loWorld.y / step.y), 0.0f, static_cast<f32>(height - 1u)));
                const u32 maxY = static_cast<u32>(std::clamp(std::ceil(hiWorld.y / step.y), 0.0f, static_cast<f32>(height - 1u)));

                for (u32 y = minY; y <= maxY; ++y)
                {
                    for (u32 x = minX; x <= maxX; ++x)
                    {
                        const glm::vec2 point = (glm::vec2(static_cast<f32>(x), static_cast<f32>(y)) + 0.5f) * step;
                        if (!IsForestCleared(cuts, point))
                            continue;
                        ++corridorTexels;
                        const u64 offset = (static_cast<u64>(y) * width + x) * 4u;
                        if (beforePixels[offset + 3u] > 0u)
                            ++forestedBeforeInCorridor;
                        if (clearedPixels[offset + 3u] != 0u)
                        {
                            ADD_FAILURE() << "Cleared canopy still has nonzero alpha ("
                                          << static_cast<u32>(clearedPixels[offset + 3u]) << ") inside corridor at (" << x
                                          << ", " << y << ")";
                            return false;
                        }
                        for (u64 ch = 0u; ch < 4u; ++ch)
                        {
                            if (restoredPixels[offset + ch] != beforePixels[offset + ch])
                            {
                                ADD_FAILURE() << "Restored canopy corridor texel (" << x << ", " << y << ") channel "
                                              << ch << " mismatch: expected "
                                              << static_cast<u32>(beforePixels[offset + ch]) << ", got "
                                              << static_cast<u32>(restoredPixels[offset + ch]);
                                return false;
                            }
                        }
                    }
                }
            }
            if (corridorTexels == 0u || forestedBeforeInCorridor == 0u)
            {
                ADD_FAILURE() << "Corridor covered " << corridorTexels << " texels with " << forestedBeforeInCorridor
                              << " forested before cut";
                return false;
            }
            if (std::memcmp(beforePixels.GetData(), restoredPixels.GetData(), static_cast<sizet>(requiredBytes)) != 0)
            {
                ADD_FAILURE() << "Restored canopy texture differs from pre-cut canopy outside corridor";
                return false;
            }
            return true;
        }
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
            // The per-frame slot inventory below maps shadow cull slot n to
            // cascade n, which holds on the uncached cascades only: with the
            // static cascade cache (#2091) a frame culls the invalidated
            // cascades' static layers in a region of their own and the moving
            // casters in the next, which retires the first region's slots
            // after their draws. So the inventory runs uncached;
            // CachedShadowCascadeEvidenceTest and ShadowFamilyVisualEvidence's
            // foliage arms hold the cached cascades' foliage.
            const ScopedUncachedCascades uncached;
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
            ASSERT_GT(renderer.GetLayerCount(), 0u);
            ReplayStrategyCuts([&](const StrategyPose& pose)
                               {
                SCOPED_TRACE(std::format("{} frame {}", pose.Name, frames));
                Look(pose, 1);
                ++frames;
                // Inspect the actual streams this frame, including the first
                // frame after each cut. The asynchronous stats ring can skip
                // captures when full, so its latest sample alone is insufficient.
                const auto frameCull = VerifyCutFrameCullViews(
                    ShadowMap::MAX_CSM_CASCADES,
                    [&](u32 slot)
                    { return renderer.IsCullViewActive(slot); },
                    [&](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
                    { return renderer.ReadbackCull(slot, view); },
                    [&](u32 slot)
                    { return renderer.GetCullStreamCapacity(slot); });
                ASSERT_TRUE(frameCull.ReadbackSucceeded);
                overflow += frameCull.Dropped;
                submitted += frameCull.MainSubmitted;
                shadows += frameCull.ShadowSubmitted;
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

    // Far levels (#2093): the cropped card with one picture a pixel, against the whole card with three, on
    // the same frames. And the least height on the screen, which has to draw fewer trees and leave the
    // forest as dense as it was, because the canopy takes over what the trees leave.
    TEST_P(ForestEvidence, TheFarLevelsLookLikeTheFullOnes)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct RestoreLever
        {
            ~RestoreLever()
            {
                Levers::SetFoliageNoFarLevels(false);
            }
        } restoreLever;
        ASSERT_TRUE(m_Terrain.HasComponent<FoliageComponent>());
        auto& foliage = m_Terrain.GetComponent<FoliageComponent>();
        auto& post = Renderer3D::GetPostProcessSettings();
        const auto luminance = [](const std::vector<u8>& frame, u32 firstRow, u32 rows)
        {
            f64 sum = 0.0;
            for (u32 y = firstRow; y < firstRow + rows; ++y)
                for (u32 x = 0; x < kWidth; ++x)
                {
                    const sizet at = 4u * (static_cast<sizet>(y) * kWidth + x);
                    sum += 0.2126 * frame[at] + 0.7152 * frame[at + 1u] + 0.0722 * frame[at + 2u];
                }
            return sum / (static_cast<f64>(rows) * kWidth);
        };
        const auto drawnRefs = [&]()
        {
            FoliageGPUCuller::Readback view;
            EXPECT_TRUE(foliage.m_Renderer->ReadbackCull(FoliageGPUCuller::ViewSlot::Main, view));
            return view.Wanted;
        };
        for (const bool temporal : { false, true })
        {
            post.TAAEnabled = temporal;
            Renderer3D::ApplyRendererSettings();
            // One picture a pixel is for a layer that dissolves (#2204). KESTREL's are solid, so the arm with a
            // temporal resolve is the one that draws it; the other compares the cropped card alone.
            bool changedFade = false;
            for (auto& layer : foliage.m_Layers)
                changedFade |= std::exchange(layer.LodSolidFade, !temporal) == temporal;
            for (const sizet pose : { sizet{ 1 }, sizet{ 2 }, sizet{ 4 } })
            {
                const std::string name = std::string(kStrategyPoses[pose].Name) + (temporal ? "_TAA" : "");
                SCOPED_TRACE(name);
                std::array<std::vector<u8>, 3> frames;
                std::array<u32, 3> refs{};
                for (sizet arm = 0; arm < frames.size(); ++arm)
                {
                    Levers::SetFoliageNoFarLevels(arm == 0);
                    const f32 least = arm == 2 ? 6.0f : 0.0f;
                    if (std::exchange(changedFade, false) || !Math::BitwiseEqual(foliage.m_Layers[0].MinScreenHeight, least))
                    {
                        for (auto& layer : foliage.m_Layers)
                            layer.MinScreenHeight = least;
                        foliage.m_NeedsRebuild = true;
                        Look(kStrategyPoses[pose], 1);
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
                        while (foliage.m_Renderer->IsRebuilding() && std::chrono::steady_clock::now() < deadline)
                            Look(kStrategyPoses[pose], 1);
                        ASSERT_FALSE(foliage.m_Renderer->IsRebuilding());
                    }
                    Look(kStrategyPoses[pose], temporal ? 24 : 6);
                    refs[arm] = drawnRefs();
                    ASSERT_NO_FATAL_FAILURE(Save("Far_" + name + (arm == 0 ? "_Full" : arm == 1 ? "_FarLevel"
                                                                                                : "_FarLevel_6px"),
                                                 frames[arm]));
                }
                const u32 changedLevel = ChangedPixels(frames[1], frames[0]);
                const u32 changedPixels = ChangedPixels(frames[2], frames[0]);
                std::cout << "[Forest far] " << PathName(GetParam()) << ' ' << name << " refs=" << refs[0] << '/' << refs[1] << '/' << refs[2]
                          << " changed=" << changedLevel << '/' << changedPixels << '\n';
                EXPECT_EQ(refs[1], refs[0]) << "the far level changes how a tree is drawn, not whether";
                EXPECT_LE(refs[2], refs[1]);
                // Bands of the picture from the horizon down: no ring of thinner or lighter forest.
                for (u32 band = 0; band < 9; ++band)
                {
                    const u32 rows = kHeight / 9u;
                    const f64 full = luminance(frames[0], band * rows, rows);
                    EXPECT_NEAR(luminance(frames[1], band * rows, rows), full, 1.0 + 0.02 * full) << "band " << band;
                    EXPECT_NEAR(luminance(frames[2], band * rows, rows), full, 1.5 + 0.04 * full) << "band " << band << " with 6 px";
                }
            }
        }
    }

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
            if (i == 1 || i == 2)
            {
                const auto poseCull = VerifyCutFrameCullViews(
                    FoliageShadowCullSlots(renderer),
                    [&](u32 slot)
                    { return renderer.IsCullViewActive(slot); },
                    [&](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
                    { return renderer.ReadbackCull(slot, view); },
                    [&](u32 slot)
                    { return renderer.GetCullStreamCapacity(slot); });
                ASSERT_TRUE(poseCull.ReadbackSucceeded);
                EXPECT_FALSE(poseCull.Dropped) << pose.Name;
                std::cout << "[Forest] " << pose.Name << " main=" << poseCull.MainSubmitted
                          << " shadows=" << poseCull.ShadowSubmitted << '\n';
                EXPECT_GT(poseCull.MainSubmitted, 500u) << pose.Name;
            }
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
        const StrategyPose overhead{ "Corridor", { 50, 2250, 0 }, 0, 89.9f };
        Look(overhead, 24);
        std::vector<u8> before;
        ASSERT_NO_FATAL_FAILURE(Save("ValleyBefore", before));
        const auto neighbourCanopies = SnapshotTileCanopies(tiles, renderer.GetCanopy());
        ASSERT_EQ(neighbourCanopies.size(), 48u);
        for (const auto& entry : neighbourCanopies)
            ASSERT_TRUE(entry.Canopy);
        const auto published = renderer.GetPublishedRebuildSerial();
        const auto oldCanopy = renderer.GetCanopy().Find(surface.m_TerrainData.get());
        const auto savedInstances = SnapshotForestInstances(renderer.GetInstanceRegistry().GetRecords(), cuts);
        ASSERT_EQ(savedInstances.size(), initial);
        ASSERT_TRUE(std::ranges::any_of(savedInstances, [](const SavedForestInstance& item)
                                        { return item.InsideCut; }));
        ASSERT_TRUE(std::ranges::any_of(savedInstances, [](const SavedForestInstance& item)
                                        { return !item.InsideCut; }));
        auto superseded = cuts;
        superseded[0].Width = 24;
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(superseded));
        // A whole rebuild first, which is what an edit that is not local falls back to, and how it
        // fails. The local edit has its turn below.
        foliage.m_NeedsRebuild = true;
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
        Look(overhead, 60);
        EXPECT_EQ(renderer.GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);
        EXPECT_EQ(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy);
        ASSERT_TRUE(foliage.m_NeedsRebuild);
        Look(overhead, 1);
        EXPECT_GT(renderer.GetPublishedRebuildSerial(), published);
        EXPECT_GT(renderer.GetRebuildTimings().PlacementMs, 0.0);
        EXPECT_GE(renderer.GetRebuildTimings().TotalMs, renderer.GetRebuildTimings().PlacementMs);
        EXPECT_GE(renderer.GetRebuildLatencyMs(), renderer.GetRebuildTimings().PlacementMs);
        EXPECT_NE(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy);
        EXPECT_LT(renderer.GetTotalInstanceCount(), initial);
        const auto clearedInstances = renderer.GetTotalInstanceCount();
        for (const auto& tree : renderer.GetInstanceRegistry().GetRecords())
            ASSERT_FALSE(cuts[0].Contains({ tree.m_Position.x, tree.m_Position.z }));
        EXPECT_TRUE(VerifyTileCanopiesRetained(neighbourCanopies, renderer.GetCanopy()));
        const auto clearedCanopy = renderer.GetCanopy().Find(surface.m_TerrainData.get());
        ASSERT_TRUE(clearedCanopy);
        Look(overhead, 23);
        std::vector<u8> valleyCleared;
        ASSERT_NO_FATAL_FAILURE(Save("ValleyCleared", valleyCleared));
        const auto clearedPixels = ChangedPixels(before, valleyCleared);
        const auto stripDiff = [&](const std::vector<u8>& lhs, const std::vector<u8>& rhs, u32 middle)
        {
            u32 changed = 0;
            for (u32 y = kHeight / 4; y < 3 * kHeight / 4; ++y)
                for (u32 x = middle - 5; x < middle + 5; ++x)
                {
                    const u32 green = 4 * (y * kWidth + x) + 1;
                    changed += std::abs(static_cast<int>(lhs[green]) - rhs[green]) > 8;
                }
            return changed;
        };
        const auto centre = stripDiff(before, valleyCleared, kWidth / 2);
        const auto outside = stripDiff(before, valleyCleared, kWidth / 2 + 64);
        EXPECT_GT(centre, outside + 100u);
        std::cout << "[Forest strip] centre=" << centre << " outside=" << outside << '\n';
        std::cout << "[Forest] removed=" << initial - renderer.GetTotalInstanceCount()
                  << " cleared pixels=" << clearedPixels << '\n';
        EXPECT_GT(clearedPixels, 100u);
        std::vector<u8> cleared;
        Look(kStrategyPoses[1], 6);
        ASSERT_NO_FATAL_FAILURE(Save("SlopeCleared", cleared));
        Look(kStrategyPoses[5], 6);
        ASSERT_NO_FATAL_FAILURE(Save("CloseCleared", cleared));
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings({}));
        Look(overhead, 24);
        EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);
        EXPECT_TRUE(VerifyForestUndoRestoresInstances(savedInstances, renderer.GetInstanceRegistry().GetRecords()));
        const auto restoredCanopy = renderer.GetCanopy().Find(surface.m_TerrainData.get());
        ASSERT_TRUE(restoredCanopy);
        RunInFrame([&]()
                   { EXPECT_TRUE(VerifyCanopyCorridorRestored(oldCanopy, clearedCanopy, restoredCanopy,
                                                              { surface.m_WorldSizeX, surface.m_WorldSizeZ }, cuts)); });
        std::vector<u8> restored;
        ASSERT_NO_FATAL_FAILURE(Save("ValleyRestored", restored));
        const auto restoredFromClearedCentre = stripDiff(valleyCleared, restored, kWidth / 2);
        const auto restoredFromClearedOutside = stripDiff(valleyCleared, restored, kWidth / 2 + 64);
        EXPECT_GT(restoredFromClearedCentre, restoredFromClearedOutside + 100u);
        const auto restoredVsBeforeCentre = stripDiff(before, restored, kWidth / 2);
        const auto restoredVsBeforeOutside = stripDiff(before, restored, kWidth / 2 + 64);
        EXPECT_LE(restoredVsBeforeCentre, restoredVsBeforeOutside + 100u);

        // The same cut and the same undo as edits of the published forest (#2092): the trees, the canopy
        // and the picture a whole rebuild gave, in the frame after the edit.
        {
            const u64 edits = renderer.GetClearingEditCount();
            const auto serial = renderer.GetPublishedRebuildSerial();
            ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(cuts));
            Look(overhead, 1);
            EXPECT_EQ(renderer.GetClearingEditCount(), edits + 1u) << "a thirty metre strip is not a rebuild";
            EXPECT_GT(renderer.GetPublishedRebuildSerial(), serial);
            EXPECT_FALSE(foliage.m_NeedsRebuild);
            EXPECT_EQ(renderer.GetTotalInstanceCount(), clearedInstances);
            for (const auto& tree : renderer.GetInstanceRegistry().GetRecords())
                ASSERT_FALSE(cuts[0].Contains({ tree.m_Position.x, tree.m_Position.z }));
            EXPECT_TRUE(VerifyTileCanopiesRetained(neighbourCanopies, renderer.GetCanopy()));
            const auto editedCanopy = renderer.GetCanopy().Find(surface.m_TerrainData.get());
            EXPECT_EQ(editedCanopy, restoredCanopy) << "the map is painted in place";
            const auto samePixels = [&](const Ref<Texture2D>& lhs, const Ref<Texture2D>& rhs, const char* what)
            {
                TArray64<u8> a;
                TArray64<u8> b;
                ASSERT_TRUE(lhs && rhs && lhs->GetData(a) && rhs->GetData(b)) << what;
                ASSERT_EQ(a.Num(), b.Num()) << what;
                EXPECT_EQ(std::memcmp(a.GetData(), b.GetData(), static_cast<sizet>(a.Num())), 0) << what;
            };
            RunInFrame([&]()
                       { samePixels(editedCanopy, clearedCanopy, "the edited canopy is not the rebuilt one"); });
            Look(overhead, 23);
            std::vector<u8> edited;
            ASSERT_NO_FATAL_FAILURE(Save("ValleyClearedByEdit", edited));
            const auto againstRebuild = stripDiff(valleyCleared, edited, kWidth / 2);
            std::cout << "[Forest edit] " << renderer.GetRebuildLatencyMs() << " ms, strip against the rebuild=" << againstRebuild << '\n';
            EXPECT_LE(againstRebuild, stripDiff(before, restored, kWidth / 2 + 64) + 100u);

            ASSERT_TRUE(surface.m_TerrainData->SetForestClearings({}));
            Look(overhead, 1);
            EXPECT_EQ(renderer.GetClearingEditCount(), edits + 2u);
            EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);
            EXPECT_TRUE(VerifyForestUndoRestoresInstances(savedInstances, renderer.GetInstanceRegistry().GetRecords()));
            RunInFrame([&]()
                       { samePixels(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy, "the undo left the canopy changed"); });
        }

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

    // =========================================================================
    // KESTREL shipping start-scene forest evidence (#2070):
    // Loads the real KestrelStart.olo terrain (winter meadow + rock + snow),
    // foliage layers, sun/sky and 45-degree Strategy Camera, and verifies both
    // StartView and HighZoom across {OpenGL, Vulkan} x {Forward, Forward+, Deferred},
    // Native / Quality / UltraPerformance upscaling, and Deferred 4x MSAA.
    // =========================================================================
    class KestrelStartForestEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
        }

        void SaveFrame(const std::string& angle, std::vector<u8>& image, bool off = false)
        {
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(image, w, h));
            ASSERT_EQ(w, kWidth);
            ASSERT_EQ(h, kHeight);
            ASSERT_EQ(image.size(), kWidth * kHeight * 4u);
            const auto name = TestRenderBackend::EvidenceName(off ? "KestrelForestOff" : "KestrelForest") +
                              PathName(GetParam()) + "_" + angle;
            MountainEvidence::WriteFrame(name, image, w, h, Renderer3D::GetRenderScale());
        }
    };

    TEST_P(KestrelStartForestEvidence, StartViewAndHighZoomAcrossMatrix)
    {
        OLO_ENSURE_GPU_OR_SKIP();
#if OLO_WITH_VULKAN
        const u64 snapshots = VulkanStorageBuffer::GetSnapshotRefusedCount();
        const u64 transfers = VulkanStorageBuffer::GetTransferRefusedCount();
        const u64 overflows = TestRenderBackend::IsVulkanProcess() ? VulkanFrameArena::Get().GetOverflowCount() : 0;
#endif
        struct RestoreProject
        {
            Ref<Project> Previous = Project::GetActive();
            Ref<AssetManagerBase> PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ~RestoreProject()
            {
                Project::RestoreActive(Previous, PreviousAssets);
            }
        } project;

        struct RestoreRenderer
        {
            RendererSettings Settings = Renderer3D::GetRendererSettings();
            PostProcessSettings Post = Renderer3D::GetPostProcessSettings();
            ShadowSettings Shadow = Renderer3D::GetShadowMap().GetSettings();
            f32 Scale = Renderer3D::GetRenderScale();
            ~RestoreRenderer()
            {
                Renderer3D::GetPostProcessSettings() = Post;
                Renderer3D::SetRenderScale(Scale);
                Renderer3D::GetRendererSettings() = Settings;
                Renderer3D::ApplyRendererSettings();
                Renderer3D::GetShadowMap().SetSettings(Shadow);
            }
        } rendererRestore;

        // Mount KestrelProject's asset tree in-memory so KestrelStart.olo's
        // "Assets/..." terrain and conifer paths resolve without loading the
        // native Kestrel game module into OloEngine-Tests (#1731).
        ProjectConfig kestrelCfg;
        kestrelCfg.Name = "KESTREL forest evidence";
        kestrelCfg.AssetDirectory = "Assets";
        const auto kestrelDir = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject";
        ASSERT_TRUE(Project::NewInMemory(kestrelDir, kestrelCfg));

        // Extract only the world/camera/lighting entities from KestrelStart.olo
        // (dropping GameModule, game-only components, scripts and HUD entities)
        // so this test renders the exact shipping terrain, winter snow meadow,
        // foliage layers, sun/sky and 45-degree Strategy Camera.
        const auto startScenePath = kestrelDir / "Assets/Scenes/KestrelStart.olo";
        const YAML::Node sourceRoot = YAML::LoadFile(startScenePath.string());
        ASSERT_TRUE(sourceRoot["Entities"] && sourceRoot["Entities"].IsSequence());
        YAML::Node filteredRoot;
        filteredRoot["Scene"] = sourceRoot["Scene"];
        filteredRoot["Version"] = sourceRoot["Version"];
        YAML::Node filteredEntities(YAML::NodeType::Sequence);
        for (const auto& ent : sourceRoot["Entities"])
        {
            const auto tagNode = ent["TagComponent"] ? ent["TagComponent"]["Tag"] : YAML::Node{};
            if (!tagNode)
                continue;
            const std::string tag = tagNode.as<std::string>("");
            if (tag != "Strategy Camera" && tag != "Prototype Massif" && tag != "Sun")
                continue;
            YAML::Node copy = YAML::Clone(ent);
            copy.remove("ScriptComponent");
            copy.remove("KestrelWeatherComponent");
            filteredEntities.push_back(copy);
        }
        filteredRoot["Entities"] = filteredEntities;
        ASSERT_EQ(filteredEntities.size(), 3u);

        YAML::Emitter emitter;
        emitter << filteredRoot;

        Ref<Scene> scene = Scene::Create();
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]()
                                           { ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(emitter.c_str())); }));
        scene->SetIs3DModeEnabled(true);
        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetCameraFrustumsVisible(false);
        scene->SetRenderingEnabled(true);
        scene->OnViewportResize(kWidth, kHeight);
        Renderer3D::OnWindowResize(kWidth, kHeight);

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = GetParam();
        settings.ShowGrid = false;
        settings.Deferred.MSAASampleCount = 1;
        auto& post = Renderer3D::GetPostProcessSettings();
        post.AutoExposureEnabled = false;
        post.Exposure = 1.0f;
        post.TAAEnabled = false;
        post.Upscale = UpscaleMode::Off;
        Renderer3D::ApplyRendererSettings();

        auto shadowSettings = Renderer3D::GetShadowMap().GetSettings();
        shadowSettings.VSM.Enabled = false;
        Renderer3D::GetShadowMap().SetSettings(shadowSettings);
        ASSERT_FALSE(Renderer3D::GetShadowMap().IsVirtualShadowMapActive());

        // Read the shipping 45-degree Strategy Camera pose and projection from KestrelStart.olo.
        Entity cameraEntity;
        for (auto e : scene->GetAllEntitiesWith<CameraComponent, TransformComponent>())
        {
            cameraEntity = Entity{ e, scene.get() };
            break;
        }
        ASSERT_TRUE(cameraEntity);
        const auto& camComp = cameraEntity.GetComponent<CameraComponent>();
        const auto& camTx = cameraEntity.GetComponent<TransformComponent>();
        const f32 startFovDeg = glm::degrees(camComp.Camera.GetPerspectiveVerticalFOV());
        ASSERT_NEAR(startFovDeg, 45.0f, 0.25f) << "KestrelStart.olo Strategy Camera must be 45-degree vertical FOV";
        const f32 nearClip = camComp.Camera.GetPerspectiveNearClip();
        const f32 farClip = camComp.Camera.GetPerspectiveFarClip();
        const glm::vec3 camEuler = camTx.GetRotationEuler();
        const StrategyPose startView{
            "StartView",
            camTx.Translation,
            glm::degrees(-camEuler.y),
            glm::degrees(-camEuler.x),
        };
        // High strategy zoom over the winter valley using the same 45-degree projection.
        const StrategyPose highZoom{ "HighZoom", { 0.0f, 1467.53f, 500.0f }, 0.0f, 60.0f };

        Entity terrainEntity;
        for (auto e : scene->GetAllEntitiesWith<TerrainComponent, FoliageComponent>())
        {
            terrainEntity = Entity{ e, scene.get() };
            break;
        }
        ASSERT_TRUE(terrainEntity);
        const auto& terrainComp = terrainEntity.GetComponent<TerrainComponent>();
        ASSERT_TRUE(terrainComp.m_Material && terrainComp.m_Material->GetLayerCount() >= 3u);
        // Confirm the ground is KestrelStart.olo's own (Benchmarks/Forest.olo has four plain layers).
        // Its snow comes from the simulation (#2165), which this extract leaves out.
        const auto& meadow = terrainComp.m_Material->GetLayer(0);
        EXPECT_EQ(meadow.Name, "Meadow");
        EXPECT_FALSE(meadow.AlbedoPath.IsEmpty());

        EditorCamera camera(startFovDeg, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), nearClip, farClip);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        const auto look = [&](const StrategyPose& pose, u32 frames)
        {
            camera.SetPose(pose.Eye, glm::radians(pose.Yaw), glm::radians(pose.Pitch));
            RunEditorFramesOn(*scene, camera, frames);
        };

        auto& foliage = terrainEntity.GetComponent<FoliageComponent>();
        // Ground cover grows around the camera and is never culled per view: only the trees count here.
        foliage.m_Layers.RemoveAll([](const FoliageLayer& layer)
                                   { return layer.CoverRadius > 0.0f; });
        foliage.m_NeedsRebuild = true;
        foliage.m_Enabled = false;
        std::vector<u8> startOff;
        std::vector<u8> highZoomOff;
        look(startView, 24);
        ASSERT_NO_FATAL_FAILURE(SaveFrame("StartView", startOff, true));
        look(highZoom, 8);
        ASSERT_NO_FATAL_FAILURE(SaveFrame("HighZoom", highZoomOff, true));

        foliage.m_Enabled = true;
        look(startView, 24);
        ASSERT_EQ(Renderer3D::GetRendererSettings().Path, GetParam());
        ASSERT_TRUE(foliage.m_Renderer);
        auto& renderer = *foliage.m_Renderer;

        auto verifyView = [&](const StrategyPose& pose, const std::vector<u8>& offFrame, u32 minShadows)
        {
            look(pose, 8);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(SaveFrame(pose.Name, frame));
            const u32 changed = ChangedPixels(frame, offFrame);
            const auto inventory = [&]()
            {
                return VerifyCutFrameCullViews(
                    FoliageShadowCullSlots(renderer),
                    [&](u32 slot)
                    { return renderer.IsCullViewActive(slot); },
                    [&](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
                    { return renderer.ReadbackCull(slot, view); },
                    [&](u32 slot)
                    { return renderer.GetCullStreamCapacity(slot); });
            };
            // The captured frame, in its cache mode: its slots, drops and main survivors.
            const auto cull = inventory();
            ASSERT_TRUE(cull.ReadbackSucceeded);
            EXPECT_FALSE(cull.Dropped) << pose.Name;
            std::cout << "[KestrelForest] " << PathName(GetParam()) << " " << pose.Name
                      << " changed=" << changed << " main=" << cull.MainSubmitted
                      << " shadows=" << cull.ShadowSubmitted << '\n';
            EXPECT_GT(changed, 1000u) << pose.Name;
            EXPECT_GT(cull.MainSubmitted, 500u) << pose.Name;
            if (minShadows == 0u)
                return;
            // The shadow survivors from frames drawn uncached. With the static
            // cascade cache (#2091) the trees' shadows sit in the far
            // cascades' static layers, so a steady cached frame culls none of
            // them (StartView: 0 cached, 19,512 uncached).
            const ScopedUncachedCascades uncached;
            look(pose, 2);
            const auto uncachedCull = inventory();
            ASSERT_TRUE(uncachedCull.ReadbackSucceeded);
            EXPECT_FALSE(uncachedCull.Dropped) << pose.Name << " uncached";
            std::cout << "[KestrelForest] " << PathName(GetParam()) << " " << pose.Name
                      << " uncached shadows=" << uncachedCull.ShadowSubmitted << '\n';
            EXPECT_GT(uncachedCull.ShadowSubmitted, minShadows) << pose.Name;
        };

        ASSERT_NO_FATAL_FAILURE(verifyView(startView, startOff, 100u));
        ASSERT_NO_FATAL_FAILURE(verifyView(highZoom, highZoomOff, 0u));

        // The play area ends at x = 5000 m, right of the middle in both (#2265). The pictures are
        // for the eye; Forest.TheForestGoesOnAcrossTheBorderOfThePlayArea measures the maps.
        for (const StrategyPose& border : { StrategyPose{ "Border6km", { 3545.0f, 5658.0f, 637.0f }, 0.0f, 55.0f },
                                            StrategyPose{ "Border2500m", { 4500.0f, 3300.0f, 637.0f }, 0.0f, 55.0f } })
        {
            foliage.m_Enabled = false;
            look(border, 8);
            std::vector<u8> off;
            ASSERT_NO_FATAL_FAILURE(SaveFrame(border.Name, off, true));
            foliage.m_Enabled = true;
            look(border, 8);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(SaveFrame(border.Name, frame));
            EXPECT_GT(ChangedPixels(frame, off), 1000u) << border.Name;
        }

        auto verifyUpscale = [&](UpscaleMode mode, const char* suffix)
        {
            Renderer3D::GetPostProcessSettings().Upscale = mode;
            std::array<std::vector<u8>, 2> modeOff{};
            const std::array poses{ startView, highZoom };
            foliage.m_Enabled = false;
            for (sizet i = 0; i < poses.size(); ++i)
            {
                look(poses[i], 8);
                ASSERT_NO_FATAL_FAILURE(SaveFrame(std::string(poses[i].Name) + suffix, modeOff[i], true));
            }
            foliage.m_Enabled = true;
            for (sizet i = 0; i < poses.size(); ++i)
            {
                look(poses[i], 8);
                const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(target);
                EXPECT_GT(target->GetActiveViewportWidth(), 0u);
                EXPECT_LT(target->GetActiveViewportWidth(), kWidth);
                std::vector<u8> frame;
                ASSERT_NO_FATAL_FAILURE(SaveFrame(std::string(poses[i].Name) + suffix, frame));
                const u32 changed = ChangedPixels(frame, modeOff[i]);
                std::cout << "[KestrelForest] " << PathName(GetParam()) << " " << poses[i].Name << suffix
                          << " activeW=" << target->GetActiveViewportWidth() << " changed=" << changed << '\n';
                EXPECT_GT(changed, 1000u) << poses[i].Name << suffix;
            }
            Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Off;
        };

        ASSERT_NO_FATAL_FAILURE(verifyUpscale(UpscaleMode::Quality, "Quality"));
        ASSERT_NO_FATAL_FAILURE(verifyUpscale(UpscaleMode::UltraPerformance, "UltraPerf"));

        // MSAA is implemented on Deferred only (DeferredSettings::MSAASampleCount);
        // verify 4x MSAA on both StartView and HighZoom against matching 4x MSAA foliage-off controls.
        if (GetParam() == RenderingPath::Deferred)
        {
            Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;
            Renderer3D::ApplyRendererSettings();
            ASSERT_EQ(Renderer3D::GetRendererSettings().Deferred.MSAASampleCount, 4u);
            std::array<std::vector<u8>, 2> msaaOff{};
            const std::array poses{ startView, highZoom };
            foliage.m_Enabled = false;
            for (sizet i = 0; i < poses.size(); ++i)
            {
                look(poses[i], 6);
                ASSERT_NO_FATAL_FAILURE(SaveFrame(std::string(poses[i].Name) + "Msaa4", msaaOff[i], true));
            }
            foliage.m_Enabled = true;
            for (sizet i = 0; i < poses.size(); ++i)
            {
                look(poses[i], 6);
                std::vector<u8> frame;
                ASSERT_NO_FATAL_FAILURE(SaveFrame(std::string(poses[i].Name) + "Msaa4", frame));
                const u32 changed = ChangedPixels(frame, msaaOff[i]);
                std::cout << "[KestrelForest] Deferred " << poses[i].Name << "Msaa4 changed=" << changed << '\n';
                EXPECT_GT(changed, 1000u) << poses[i].Name << "Msaa4";
            }
            Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 1;
            Renderer3D::ApplyRendererSettings();
        }

        // Release the scene before RestoreProject restores the previous active project.
        scene.Reset();
#if OLO_WITH_VULKAN
        if (TestRenderBackend::IsVulkanProcess())
        {
            EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), snapshots);
            EXPECT_EQ(VulkanStorageBuffer::GetTransferRefusedCount(), transfers);
            EXPECT_EQ(VulkanFrameArena::Get().GetOverflowCount(), overflows);
        }
#endif
    }

    TEST_P(KestrelStartForestEvidence, StartViewAndHighZoomFrameTimeReport)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (Options().PerfMachine.empty() && !Env::Get("OLO_KESTREL_FOREST_TIMING"))
        {
            GTEST_SKIP() << "pass --olo-perf-machine=<tag> or set OLO_KESTREL_FOREST_TIMING=1 to run the "
                            "1080p frame-time report (keeps daytime sweeps off GPU timing)";
        }
        // Hardware-GPU timing report: skip on CPU software rasterizers (llvmpipe / lavapipe /
        // SwiftShader / GDI Generic / Microsoft Basic Render Driver) so cross-vendor software CI
        // does not spend tens of minutes timing 1080p frames.
        if (TestRenderBackend::IsVulkanProcess())
        {
#if OLO_WITH_VULKAN
            const VulkanDevice* device = VulkanDevice::Get();
            if (device != nullptr && VulkanCapabilities::Evaluate(device->GetPhysicalDevice()).IsSoftware)
            {
                GTEST_SKIP() << "hardware GPU required for KestrelStartForestEvidence frame-time report "
                                "(software Vulkan device detected)";
            }
#endif
        }
        else if (const auto* glRenderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER)))
        {
            std::string lower(glRenderer);
            for (char& ch : lower)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (lower.find("llvmpipe") != std::string::npos || lower.find("softpipe") != std::string::npos ||
                lower.find("swiftshader") != std::string::npos || lower.find("gdi generic") != std::string::npos ||
                lower.find("microsoft basic render driver") != std::string::npos)
            {
                GTEST_SKIP() << "hardware GPU required for KestrelStartForestEvidence frame-time report "
                                "(software OpenGL renderer: "
                             << glRenderer << ")";
            }
        }
#if OLO_WITH_VULKAN
        const u64 snapshots = VulkanStorageBuffer::GetSnapshotRefusedCount();
        const u64 transfers = VulkanStorageBuffer::GetTransferRefusedCount();
        const u64 overflows = TestRenderBackend::IsVulkanProcess() ? VulkanFrameArena::Get().GetOverflowCount() : 0;
#endif
        struct RestoreProject
        {
            Ref<Project> Previous = Project::GetActive();
            Ref<AssetManagerBase> PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ~RestoreProject()
            {
                Project::RestoreActive(Previous, PreviousAssets);
            }
        } project;

        struct RestoreRenderer
        {
            RendererSettings Settings = Renderer3D::GetRendererSettings();
            PostProcessSettings Post = Renderer3D::GetPostProcessSettings();
            ShadowSettings Shadow = Renderer3D::GetShadowMap().GetSettings();
            f32 Scale = Renderer3D::GetRenderScale();
            ~RestoreRenderer()
            {
                Renderer3D::GetPostProcessSettings() = Post;
                Renderer3D::SetRenderScale(Scale);
                Renderer3D::GetRendererSettings() = Settings;
                Renderer3D::ApplyRendererSettings();
                Renderer3D::GetShadowMap().SetSettings(Shadow);
            }
        } rendererRestore;

        ProjectConfig kestrelCfg;
        kestrelCfg.Name = "KESTREL forest timing";
        kestrelCfg.AssetDirectory = "Assets";
        const auto kestrelDir = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject";
        ASSERT_TRUE(Project::NewInMemory(kestrelDir, kestrelCfg));

        const auto startScenePath = kestrelDir / "Assets/Scenes/KestrelStart.olo";
        const YAML::Node sourceRoot = YAML::LoadFile(startScenePath.string());
        ASSERT_TRUE(sourceRoot["Entities"] && sourceRoot["Entities"].IsSequence());
        YAML::Node filteredRoot;
        filteredRoot["Scene"] = sourceRoot["Scene"];
        filteredRoot["Version"] = sourceRoot["Version"];
        YAML::Node filteredEntities(YAML::NodeType::Sequence);
        for (const auto& ent : sourceRoot["Entities"])
        {
            const auto tagNode = ent["TagComponent"] ? ent["TagComponent"]["Tag"] : YAML::Node{};
            if (!tagNode)
                continue;
            const std::string tag = tagNode.as<std::string>("");
            if (tag != "Strategy Camera" && tag != "Prototype Massif" && tag != "Sun")
                continue;
            YAML::Node copy = YAML::Clone(ent);
            copy.remove("ScriptComponent");
            copy.remove("KestrelWeatherComponent");
            filteredEntities.push_back(copy);
        }
        filteredRoot["Entities"] = filteredEntities;
        ASSERT_EQ(filteredEntities.size(), 3u);

        YAML::Emitter emitter;
        emitter << filteredRoot;

        Ref<Scene> scene = Scene::Create();
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]()
                                           { ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(emitter.c_str())); }));
        scene->SetIs3DModeEnabled(true);
        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetCameraFrustumsVisible(false);
        scene->SetRenderingEnabled(true);
        scene->OnViewportResize(kWidth, kHeight);
        Renderer3D::OnWindowResize(kWidth, kHeight);

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = GetParam();
        settings.ShowGrid = false;
        settings.Deferred.MSAASampleCount = 1;
        auto& post = Renderer3D::GetPostProcessSettings();
        post.AutoExposureEnabled = false;
        post.Exposure = 1.0f;
        post.TAAEnabled = false;
        post.Upscale = UpscaleMode::Off;
        Renderer3D::ApplyRendererSettings();

        auto shadowSettings = Renderer3D::GetShadowMap().GetSettings();
        shadowSettings.VSM.Enabled = false;
        Renderer3D::GetShadowMap().SetSettings(shadowSettings);
        ASSERT_FALSE(Renderer3D::GetShadowMap().IsVirtualShadowMapActive());

        Entity cameraEntity;
        for (auto e : scene->GetAllEntitiesWith<CameraComponent, TransformComponent>())
        {
            cameraEntity = Entity{ e, scene.get() };
            break;
        }
        ASSERT_TRUE(cameraEntity);
        const auto& camComp = cameraEntity.GetComponent<CameraComponent>();
        const auto& camTx = cameraEntity.GetComponent<TransformComponent>();
        const f32 startFovDeg = glm::degrees(camComp.Camera.GetPerspectiveVerticalFOV());
        const f32 nearClip = camComp.Camera.GetPerspectiveNearClip();
        const f32 farClip = camComp.Camera.GetPerspectiveFarClip();
        const glm::vec3 camEuler = camTx.GetRotationEuler();
        const StrategyPose startView{
            "StartView",
            camTx.Translation,
            glm::degrees(-camEuler.y),
            glm::degrees(-camEuler.x),
        };
        const StrategyPose highZoom{ "HighZoom", { 0.0f, 1467.53f, 500.0f }, 0.0f, 60.0f };

        Entity terrainEntity;
        for (auto e : scene->GetAllEntitiesWith<TerrainComponent, FoliageComponent>())
        {
            terrainEntity = Entity{ e, scene.get() };
            break;
        }
        ASSERT_TRUE(terrainEntity);

        EditorCamera camera(startFovDeg, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), nearClip, farClip);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        auto& foliage = terrainEntity.GetComponent<FoliageComponent>();

        const auto percentile = [](std::vector<f64> values, f64 p) -> f64
        {
            if (values.empty())
                return -1.0;
            std::ranges::sort(values);
            const sizet idx = static_cast<sizet>(std::ceil(p * static_cast<f64>(values.size())));
            return values[std::min(values.size() - 1u, idx > 0u ? idx - 1u : 0u)];
        };
        const auto medianOf = [](std::vector<f64> values) -> f64
        {
            if (values.empty())
                return -1.0;
            std::ranges::sort(values);
            const sizet mid = values.size() / 2u;
            return (values.size() % 2u == 1u) ? values[mid] : 0.5 * (values[mid - 1u] + values[mid]);
        };

        const char* backendTag = TestRenderBackend::IsVulkanProcess() ? "Vulkan" : "OpenGL";
        constexpr u32 kWarmupFrames = 24u;
        constexpr u32 kMeasureFrames = 120u;

        auto measureCase = [&](const StrategyPose& pose, const char* modeLabel, UpscaleMode mode, bool enableFoliage)
        {
            foliage.m_Enabled = enableFoliage;
            Renderer3D::GetPostProcessSettings().Upscale = mode;
            camera.SetPose(pose.Eye, glm::radians(pose.Yaw), glm::radians(pose.Pitch));

            // Confirm the forest has finished publishing nonzero instances before
            // starting warmup so a retry window cannot contaminate measured frames.
            if (enableFoliage)
            {
                constexpr u32 kReadyDeadlineFrames = 240u;
                bool forestReady = false;
                for (u32 waitFrame = 0; waitFrame < kReadyDeadlineFrames; ++waitFrame)
                {
                    RunEditorFramesOn(*scene, camera, 1u);
                    if (foliage.m_Renderer && !foliage.m_Renderer->IsRebuilding() &&
                        foliage.m_Renderer->GetTotalInstanceCount() > 0u)
                    {
                        forestReady = true;
                        break;
                    }
                }
                ASSERT_TRUE(forestReady) << pose.Name << " " << modeLabel
                                         << ": forest did not publish nonzero instances within "
                                         << kReadyDeadlineFrames << " frames";
            }

            RunEditorFramesOn(*scene, camera, kWarmupFrames);

            // Mark the last warmup frame issued (CurrentFrameNumber, not the lagged
            // FrameNumber) so delayed warmup queries resolving on measured ticks are excluded.
            const u64 warmupEndFrame = GPUPassTimerPool::GetInstance().GetLastFrameTimings().CurrentFrameNumber;
            u64 lastAcceptedGpuFrame = warmupEndFrame;

            std::vector<f64> gpuFrameSamples;
            std::vector<f64> cpuFrameSamples;
            std::vector<f64> foliagePassSamples;
            std::vector<f64> csmCastersSamples;
            std::vector<f64> sceneColorSamples;
            gpuFrameSamples.reserve(kMeasureFrames);
            cpuFrameSamples.reserve(kMeasureFrames);
            foliagePassSamples.reserve(kMeasureFrames);
            csmCastersSamples.reserve(kMeasureFrames);
            sceneColorSamples.reserve(kMeasureFrames);

            const auto recordMeasuredGpuSample = [&](const GPUPassTimerPool::FrameTimings& gpu, u64 maxFrame)
            {
                if (gpu.FrameNumber <= lastAcceptedGpuFrame || gpu.FrameNumber <= warmupEndFrame ||
                    gpu.FrameNumber > maxFrame || gpu.IsStale() || !gpu.Frame.IsValid())
                    return;
                lastAcceptedGpuFrame = gpu.FrameNumber;
                gpuFrameSamples.push_back(gpu.Frame.GpuMs);

                f64 folSum = 0.0;
                f64 csmSum = 0.0;
                f64 sceneCol = 0.0;
                bool hasSceneCol = false;
                for (const auto& pass : gpu.Passes)
                {
                    if (!pass.IsValid())
                        continue;
                    const auto name = pass.Name.ToView();
                    if (name == "FoliageCull" || name == "FoliagePrepassPass" || name == "FoliagePass" ||
                        name == "ShadowPass/Csm/FoliageCull" || name == "ShadowPass/Csm/FoliageCasters")
                    {
                        folSum += pass.Sample.GpuMs;
                    }
                    if (name == "ShadowPass/Csm/FoliageCasters")
                    {
                        csmSum += pass.Sample.GpuMs;
                    }
                    if (name == "ScenePass/Color")
                    {
                        sceneCol += pass.Sample.GpuMs;
                        hasSceneCol = true;
                    }
                }
                foliagePassSamples.push_back(folSum);
                csmCastersSamples.push_back(csmSum);
                if (hasSceneCol)
                    sceneColorSamples.push_back(sceneCol);
            };

            for (u32 i = 0; i < kMeasureFrames; ++i)
            {
                const auto t0 = std::chrono::steady_clock::now();
                RunEditorFramesOn(*scene, camera, 1u);
                const f64 cpuMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
                cpuFrameSamples.push_back(cpuMs);

                const auto gpu = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                recordMeasuredGpuSample(gpu, gpu.CurrentFrameNumber);
            }

            // Drain up to one ring of trailing frames to collect delayed queries
            // that belong strictly to the measured frame range (warmupEndFrame, measureEndFrame].
            const u64 measureEndFrame = GPUPassTimerPool::GetInstance().GetLastFrameTimings().CurrentFrameNumber;
            for (u32 drain = 0; drain < GPUPassTimerPool::kSlotCount && lastAcceptedGpuFrame < measureEndFrame; ++drain)
            {
                RunEditorFramesOn(*scene, camera, 1u);
                const auto gpu = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                recordMeasuredGpuSample(gpu, measureEndFrame);
            }

            u32 mainSub = 0u;
            u32 shadowSub = 0u;
            u32 totalInst = 0u;
            if (enableFoliage && foliage.m_Renderer)
            {
                auto& renderer = *foliage.m_Renderer;
                totalInst = renderer.GetTotalInstanceCount();
                const auto cull = VerifyCutFrameCullViews(
                    FoliageShadowCullSlots(renderer),
                    [&](u32 slot)
                    { return renderer.IsCullViewActive(slot); },
                    [&](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
                    { return renderer.ReadbackCull(slot, view); },
                    [&](u32 slot)
                    { return renderer.GetCullStreamCapacity(slot); });
                if (cull.ReadbackSucceeded)
                {
                    mainSub = cull.MainSubmitted;
                    shadowSub = cull.ShadowSubmitted;
                }
            }

            const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            const u32 activeW = target ? target->GetActiveViewportWidth() : 0u;
            const u32 activeH = target ? target->GetActiveViewportHeight() : 0u;

            std::cout << std::format(
                "[KestrelForestTiming] {} {} {} {} ({}x{}) gpuN={} gpuMed={:.3f}ms gpuP95={:.3f}ms "
                "cpuMed={:.3f}ms cpuP95={:.3f}ms folMed={:.3f}ms folP95={:.3f}ms csmMed={:.3f}ms "
                "sceneColMed={:.3f}ms totalInst={} main={} shadows={}\n",
                backendTag, PathName(GetParam()), pose.Name, modeLabel, activeW, activeH,
                gpuFrameSamples.size(), medianOf(gpuFrameSamples), percentile(gpuFrameSamples, 0.95),
                medianOf(cpuFrameSamples), percentile(cpuFrameSamples, 0.95),
                medianOf(foliagePassSamples), percentile(foliagePassSamples, 0.95),
                medianOf(csmCastersSamples), medianOf(sceneColorSamples),
                totalInst, mainSub, shadowSub);

            EXPECT_GT(gpuFrameSamples.size(), 50u) << pose.Name << " " << modeLabel;
            Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Off;
        };

        for (const auto& pose : std::array{ startView, highZoom })
        {
            ASSERT_NO_FATAL_FAILURE(measureCase(pose, "FoliageOff_Native", UpscaleMode::Off, false));
            ASSERT_NO_FATAL_FAILURE(measureCase(pose, "Native", UpscaleMode::Off, true));
            ASSERT_NO_FATAL_FAILURE(measureCase(pose, "Quality", UpscaleMode::Quality, true));
            ASSERT_NO_FATAL_FAILURE(measureCase(pose, "UltraPerf", UpscaleMode::UltraPerformance, true));
        }

        scene.Reset();
#if OLO_WITH_VULKAN
        if (TestRenderBackend::IsVulkanProcess())
        {
            EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), snapshots);
            EXPECT_EQ(VulkanStorageBuffer::GetTransferRefusedCount(), transfers);
            EXPECT_EQ(VulkanFrameArena::Get().GetOverflowCount(), overflows);
        }
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, KestrelStartForestEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });

    namespace
    {
        struct PlacedTerrainData final : TerrainData
        {
            static void* operator new(sizet, void* storage) noexcept
            {
                return storage;
            }
            static void operator delete(void*, void*) noexcept {}
            static void operator delete(void*) noexcept {}
        };

        FoliageLayer MakeContractSpecies(f32 density = 0.004f)
        {
            FoliageLayer layer;
            layer.Density = density;
            layer.MinHeight = 12.0f;
            layer.MaxHeight = 18.0f;
            layer.UseAltitudeBand = true;
            layer.MaxAltitude = 1200.0f;
            layer.MaxSlopeAngle = 40.0f;
            layer.FadeStartDistance = 40.0f;
            layer.ViewDistance = 90.0f;
            return layer;
        }

        Ref<TerrainData> MakeContractRecipeTerrain(const std::filesystem::path& dir, u8 greyValue = 128u)
        {
            TArray<u8> pixels;
            pixels.Init(greyValue, 257u * 257u);
            const auto heightPath = dir / "centre.png";
            if (stbi_write_png(heightPath.string().c_str(), 257, 257, 1, pixels.GetData(), 257) == 0)
                return nullptr;
            const auto recipePath = dir / "forest.terrain.json";
            std::ofstream(recipePath) << R"({"Terrain":{"Heightmap":"centre.png","Forest":{"PatchMetres":20,"Seed":7,"CasterDistance":68,"Openings":[]}}})";
            return TerrainData::LoadResident(recipePath);
        }

        Ref<TerrainData> MakeContractHorizonRecipeTerrain(const std::filesystem::path& dir, u8 greyValue = 128u)
        {
            TArray<u8> centrePixels;
            centrePixels.Init(greyValue, 257u * 257u);
            const auto heightPath = dir / "centre.png";
            if (stbi_write_png(heightPath.string().c_str(), 257, 257, 1, centrePixels.GetData(), 257) == 0)
                return nullptr;

            const auto horizonDir = dir / "horizon";
            std::filesystem::create_directories(horizonDir);
            TArray<u8> tilePixels;
            tilePixels.Init(96u, 65u * 65u);
            for (i32 z = -1; z <= 1; ++z)
            {
                for (i32 x = -1; x <= 1; ++x)
                {
                    if (x == 0 && z == 0)
                        continue;
                    const auto tilePath = horizonDir / std::format("tile_{}_{}.png", x, z);
                    if (stbi_write_png(tilePath.string().c_str(), 65, 65, 1, tilePixels.GetData(), 65) == 0)
                        return nullptr;
                }
            }

            const auto recipePath = dir / "forest.terrain.json";
            std::ofstream(recipePath)
                << R"({"Terrain":{"Heightmap":"centre.png","Forest":{"PatchMetres":20,"Seed":7,"CasterDistance":68,"Openings":[]}},"Crops":{"Horizon":{"Directory":"horizon","RadiusTiles":1,"TileResolution":65}}})";
            return TerrainData::LoadResident(recipePath);
        }

        ForestPlacements PlaceContractForest(const TerrainData& terrain, const TArray<FoliageLayer>& layers,
                                             glm::vec3 dimensions)
        {
            const auto masks = FoliagePlacement::SnapshotMasks(nullptr, &terrain);
            ForestPlacements rows;
            rows.SetNum(layers.Num());
            for (i32 i = 0, count = layers.Num(); i < count; ++i)
            {
                FoliagePlacement::GenerateLayer(layers[i], static_cast<u32>(i), terrain.GetHeightData(),
                                                terrain.GetResolution(), masks, dimensions.x, dimensions.y,
                                                dimensions.z, rows[i]);
            }
            return rows;
        }

        std::optional<u8> ReadTextureAlpha(const Ref<Texture2D>& texture, u32 x, u32 y)
        {
            if (!texture)
            {
                ADD_FAILURE() << "Cannot read alpha from a null texture";
                return std::nullopt;
            }
            if (x >= texture->GetWidth() || y >= texture->GetHeight())
            {
                ADD_FAILURE() << "Texel (" << x << ", " << y << ") is outside texture dimensions "
                              << texture->GetWidth() << "x" << texture->GetHeight();
                return std::nullopt;
            }
            TArray64<u8> pixels;
            if (!texture->GetData(pixels))
            {
                ADD_FAILURE() << "Texture2D::GetData failed";
                return std::nullopt;
            }
            const u64 requiredBytes = static_cast<u64>(texture->GetWidth()) * texture->GetHeight() * 4u;
            const u64 offset = (static_cast<u64>(y) * texture->GetWidth() + x) * 4u + 3u;
            if (static_cast<u64>(pixels.Num()) < requiredBytes || offset >= static_cast<u64>(pixels.Num()))
            {
                ADD_FAILURE() << "Insufficient readback bytes: got " << pixels.Num() << ", needed " << requiredBytes;
                return std::nullopt;
            }
            return pixels[offset];
        }

        // A texel under a tree near the middle of a map: the tiles beside the
        // terrain show single crowns, so a fixed texel can lie between two.
        std::optional<glm::uvec2> CrownNearMiddle(const Ref<Texture2D>& texture)
        {
            TArray64<u8> pixels;
            if (!texture || !texture->GetData(pixels) ||
                pixels.Num() < static_cast<i64>(texture->GetWidth()) * texture->GetHeight() * 4)
            {
                ADD_FAILURE() << "Cannot read a canopy map";
                return std::nullopt;
            }
            const glm::uvec2 middle(texture->GetWidth() / 2u, texture->GetHeight() / 2u);
            std::optional<glm::uvec2> best;
            u8 most = 0u;
            for (u32 y = middle.y - middle.y / 8u; y < middle.y + middle.y / 8u; ++y)
                for (u32 x = middle.x - middle.x / 8u; x < middle.x + middle.x / 8u; ++x)
                    if (const u8 cover = pixels[(static_cast<i64>(y) * texture->GetWidth() + x) * 4 + 3]; cover > most)
                    {
                        most = cover;
                        best = glm::uvec2(x, y);
                    }
            if (!best)
                ADD_FAILURE() << "No tree near the middle of the canopy map";
            return best;
        }
    } // namespace

    class ForestContract : public RendererAttachedTest
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(64, 64);
        }
    };

    TEST_F(ForestContract, CanopyPrunesStreamedOutTiles)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-prune"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies());
        const auto trees = PlaceContractForest(*centre, layers, dimensions);

        auto tileA = Ref<TerrainTile>::Create();
        tileA->WorldOrigin = { -128.0f, 0.0f, 0.0f };
        tileA->CreateFlat(65u, 0.5f);

        auto tileB = Ref<TerrainTile>::Create();
        tileB->WorldOrigin = { 128.0f, 0.0f, 0.0f };
        tileB->CreateFlat(65u, 0.5f);

        ForestCanopy canopy;
        RunInFrame([&]()
                   {
                       TArray<Ref<TerrainTile>> both;
                       both.Add(tileA);
                       both.Add(tileB);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, both, false));
                       EXPECT_EQ(canopy.GetCachedMapCount(), 3u);
                       EXPECT_TRUE(canopy.Find(centre.get()));
                       EXPECT_TRUE(canopy.Find(tileA->GetTerrainData().get()));
                       EXPECT_TRUE(canopy.Find(tileB->GetTerrainData().get()));

                       const auto unloadedData = tileB->GetTerrainData();
                       tileB->Unload();
                       TArray<Ref<TerrainTile>> onlyA;
                       onlyA.Add(tileA);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, onlyA, false));
                       EXPECT_EQ(canopy.GetCachedMapCount(), 2u);
                       EXPECT_FALSE(canopy.Find(unloadedData.get()));

                       tileB->CreateFlat(65u, 0.5f);
                       TArray<Ref<TerrainTile>> streamedBackIn;
                       streamedBackIn.Add(tileA);
                       streamedBackIn.Add(tileB);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, streamedBackIn, false));
                       EXPECT_EQ(canopy.GetCachedMapCount(), 3u);
                       EXPECT_TRUE(canopy.Find(tileB->GetTerrainData().get())); });
    }

    // Grading a piste used to paint the forest of every tile around the play area again.
    TEST_F(ForestContract, AGradeInThePlayAreaKeepsTheMapsAroundIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-grade"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies());
        const auto trees = PlaceContractForest(*centre, layers, dimensions);
        TArray<Ref<TerrainTile>> tiles;
        for (const f32 x : { -128.0f, 128.0f })
        {
            auto tile = Ref<TerrainTile>::Create();
            tile->WorldOrigin = { x, 0.0f, 0.0f };
            tile->CreateFlat(65u, 0.5f);
            tiles.Add(tile);
        }
        const auto west = tiles[0]->GetTerrainData();
        auto east = tiles[1]->GetTerrainData();

        ForestCanopy canopy;
        RunInFrame([&]()
                   {
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       const auto own = canopy.Find(centre.get());
                       const auto westMap = canopy.Find(west.get());
                       const auto eastMap = canopy.Find(east.get());
                       ASSERT_TRUE(own && westMap && eastMap);

                       TArray<f32> level;
                       level.Init(0.5f, 20 * 20);
                       ASSERT_TRUE(centre->ReplaceRegion(100, 100, 20, 20, { level.GetData(), static_cast<sizet>(level.Num()) }));
                       // The streamer moves the shared posts of a tile and uploads it.
                       east->UploadToGPU();
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       EXPECT_NE(canopy.Find(centre.get()), own);
                       EXPECT_EQ(canopy.Find(west.get()), westMap);
                       EXPECT_NE(canopy.Find(east.get()), eastMap);

                       // A tile that arrives beside another has crowns that reach into it.
                       auto corner = Ref<TerrainTile>::Create();
                       corner->WorldOrigin = { -128.0f, 0.0f, 128.0f };
                       corner->CreateFlat(65u, 0.5f);
                       tiles.Add(corner);
                       const auto eastAgain = canopy.Find(east.get());
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       EXPECT_NE(canopy.Find(west.get()), westMap);
                       EXPECT_EQ(canopy.Find(east.get()), eastAgain); });
    }

    TEST_F(ForestContract, ReusedTerrainDataAddressGetsDistinctCanopyAndSourceIdentity)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-reused-addr"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.02f));
        const auto trees = PlaceContractForest(*centre, layers, dimensions);

        RunInFrame([&]()
                   {
                       ForestCanopy canopy;
                       alignas(PlacedTerrainData) std::byte tileStorage[sizeof(PlacedTerrainData)];

                       Ref<TerrainData> firstTileData(::new (static_cast<void*>(tileStorage)) PlacedTerrainData());
                       TArray<f32> viableHeights;
                       viableHeights.Init(0.5f, 65u * 65u);
                       firstTileData->SetHeights(65u, std::move(viableHeights));
                       const TerrainData* const firstTileAddress = firstTileData.get();
                       const u64 firstTileId = firstTileData->GetRuntimeId();

                       auto tile1 = Ref<TerrainTile>::Create();
                       tile1->WorldOrigin = { -128.0f, 0.0f, 0.0f };
                       tile1->SetTerrainData(firstTileData);
                       TArray<Ref<TerrainTile>> firstSet;
                       firstSet.Add(tile1);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, firstSet, false));
                       const auto firstTexture = canopy.Find(firstTileData.get());
                       ASSERT_TRUE(firstTexture);
                       const auto crown = CrownNearMiddle(firstTexture);
                       ASSERT_TRUE(crown.has_value());
                       const auto firstAlpha = ReadTextureAlpha(firstTexture, crown->x, crown->y);
                       ASSERT_TRUE(firstAlpha.has_value());
                       EXPECT_GT(*firstAlpha, 0u);

                       firstSet.Reset();
                       tile1.Reset();
                       ASSERT_EQ(firstTileData->GetRefCount(), 1u);
                       firstTileData.Reset();

                       Ref<TerrainData> secondTileData(::new (static_cast<void*>(tileStorage)) PlacedTerrainData());
                       ASSERT_EQ(secondTileData.get(), firstTileAddress);
                       ASSERT_GT(secondTileData->GetRuntimeId(), firstTileId);
                       TArray<f32> barrenHeights;
                       barrenHeights.Init(0.95f, 65u * 65u);
                       secondTileData->SetHeights(65u, std::move(barrenHeights));

                       auto tile2 = Ref<TerrainTile>::Create();
                       tile2->WorldOrigin = { -128.0f, 0.0f, 0.0f };
                       tile2->SetTerrainData(secondTileData);
                       TArray<Ref<TerrainTile>> secondSet;
                       secondSet.Add(tile2);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, secondSet, false));
                       const auto secondTexture = canopy.Find(secondTileData.get());
                       ASSERT_TRUE(secondTexture);
                       EXPECT_NE(secondTexture, firstTexture);
                       const auto secondAlpha = ReadTextureAlpha(secondTexture, crown->x, crown->y);
                       ASSERT_TRUE(secondAlpha.has_value());
                       EXPECT_EQ(*secondAlpha, 0u);

                       secondSet.Reset();
                       tile2.Reset();
                       ASSERT_EQ(secondTileData->GetRefCount(), 1u);
                       secondTileData.Reset();

                       alignas(PlacedTerrainData) std::byte centreStorage[sizeof(PlacedTerrainData)];
                       auto* firstCentre = ::new (static_cast<void*>(centreStorage)) PlacedTerrainData();
                       firstCentre->CreateFlat(17u, 0.5f);
                       const TerrainData* const firstCentreAddress = firstCentre;
                       const u64 firstCentreId = firstCentre->GetRuntimeId();
                       const u64 firstCentreRev = firstCentre->GetHeightRevision();

                       auto renderer = Ref<FoliageRenderer>::Create();
                       renderer->GenerateInstances(layers, *firstCentre, nullptr, dimensions.x, dimensions.y, dimensions.z);
                       EXPECT_GT(renderer->GetTotalInstanceCount(), 0u);
                       EXPECT_FALSE(renderer->HasTerrainSourceChanges(*firstCentre, nullptr, dimensions.x, dimensions.y, dimensions.z));
                       firstCentre->~PlacedTerrainData();

                       auto* secondCentre = ::new (static_cast<void*>(centreStorage)) PlacedTerrainData();
                       ASSERT_EQ(static_cast<const TerrainData*>(secondCentre), firstCentreAddress);
                       ASSERT_GT(secondCentre->GetRuntimeId(), firstCentreId);
                       secondCentre->CreateFlat(17u, 0.95f);
                       ASSERT_EQ(secondCentre->GetHeightRevision(), firstCentreRev);

                       EXPECT_TRUE(renderer->HasTerrainSourceChanges(*secondCentre, nullptr, dimensions.x, dimensions.y, dimensions.z));
                       secondCentre->~PlacedTerrainData(); });
    }

    TEST_F(ForestContract, ChangedForestMaskRegeneratesHorizonCanopy)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-mask-change"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.02f));

        auto tile = Ref<TerrainTile>::Create();
        tile->WorldOrigin = { -128.0f, 0.0f, 0.0f };
        tile->CreateFlat(65u, 0.5f);
        TArray<Ref<TerrainTile>> tiles;
        tiles.Add(tile);

        RunInFrame([&]()
                   {
                       ForestCanopy canopy;
                       const auto initialTrees = PlaceContractForest(*centre, layers, dimensions);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, initialTrees, tiles, false));
                       const auto horizonBefore = canopy.Find(tile->GetTerrainData().get());
                       ASSERT_TRUE(horizonBefore);
                       const auto crown = CrownNearMiddle(horizonBefore);
                       ASSERT_TRUE(crown.has_value());
                       const auto beforeAlpha = ReadTextureAlpha(horizonBefore, crown->x, crown->y);
                       ASSERT_TRUE(beforeAlpha.has_value());
                       EXPECT_GT(*beforeAlpha, 0u);

                       auto renderer = Ref<FoliageRenderer>::Create();
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y, dimensions.z, nullptr, true));
                       EXPECT_FALSE(renderer->HasTerrainSourceChanges(*centre, nullptr, dimensions.x, dimensions.y, dimensions.z));

                       const u64 idBefore = centre->GetRuntimeId();
                       const u64 revBefore = centre->GetHeightRevision();
                       ForestMask opened{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f };
                       opened.Openings.Add(glm::vec3(-64.0f, 64.0f, 96.0f));
                       ASSERT_TRUE(centre->SetForestMask(opened));
                       ASSERT_EQ(centre->GetRuntimeId(), idBefore);
                       ASSERT_EQ(centre->GetHeightRevision(), revBefore);

                       EXPECT_TRUE(renderer->HasTerrainSourceChanges(*centre, nullptr, dimensions.x, dimensions.y, dimensions.z));

                       const auto updatedTrees = PlaceContractForest(*centre, layers, dimensions);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, updatedTrees, tiles, false));
                       const auto horizonAfter = canopy.Find(tile->GetTerrainData().get());
                       ASSERT_TRUE(horizonAfter);
                       EXPECT_NE(horizonAfter, horizonBefore);
                       const auto afterAlpha = ReadTextureAlpha(horizonAfter, crown->x, crown->y);
                       ASSERT_TRUE(afterAlpha.has_value());
                       EXPECT_EQ(*afterAlpha, 0u); });
    }

    TEST_F(ForestContract, ChangedFoliageTextureInvalidatesRetainedHorizonCanopy)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto dir = TempDir("canopy-tex-invalidate");
        auto centre = MakeContractRecipeTerrain(dir);
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        auto writeSolidPng = [&](const std::filesystem::path& path, u8 r, u8 g, u8 b)
        {
            std::array<u8, 4 * 4 * 4> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = 255;
            }
            ASSERT_NE(stbi_write_png(path.string().c_str(), 4, 4, 4, px.data(), 16), 0);
        };

        const auto texPath = dir / "SpeciesBough.png";
        writeSolidPng(texPath, 20, 210, 30);
        std::ofstream(dir / "Species.mtl") << "newmtl SpeciesFoliage\nmap_Kd SpeciesBough.png\n";
        const auto objPath = dir / "Species.obj";
        std::ofstream(objPath) << "mtllib Species.mtl\nusemtl SpeciesFoliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        auto layer = MakeContractSpecies(0.02f);
        layer.BaseColor = glm::vec3(1.0f);
        layer.MeshPath = objPath.string();
        layers.Add(layer);

        auto tile = Ref<TerrainTile>::Create();
        tile->WorldOrigin = { -128.0f, 0.0f, 0.0f };
        tile->CreateFlat(65u, 0.5f);
        TArray<Ref<TerrainTile>> tiles;
        tiles.Add(tile);

        auto readPixel = [](const Ref<Texture2D>& texture, u32 x, u32 y) -> std::array<u8, 4>
        {
            TArray64<u8> pixels;
            if (!texture || !texture->GetData(pixels))
                return { 0, 0, 0, 0 };
            const i64 offset = (static_cast<i64>(y) * static_cast<i64>(texture->GetWidth()) + static_cast<i64>(x)) * 4;
            if (offset + 3 >= pixels.Num())
                return { 0, 0, 0, 0 };
            return { pixels[offset + 0], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3] };
        };

        RunInFrame([&]()
                   {
                       ForestCanopy canopy;
                       const auto trees = PlaceContractForest(*centre, layers, dimensions);
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       const auto horizonGreen = canopy.Find(tile->GetTerrainData().get());
                       ASSERT_TRUE(horizonGreen);
                       const auto crown = CrownNearMiddle(horizonGreen);
                       ASSERT_TRUE(crown.has_value());
                       const auto greenPx = readPixel(horizonGreen, crown->x, crown->y);
                       EXPECT_GT(greenPx[3], 0u);
                       EXPECT_GT(greenPx[1], greenPx[2] + 30u);

                       // An interior clearing with unchanged PNG retains the horizon map.
                       const std::array interiorCut{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 8.0f } };
                       ASSERT_TRUE(centre->SetForestClearings(interiorCut));
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       EXPECT_EQ(canopy.Find(tile->GetTerrainData().get()), horizonGreen);

                       // Replacing the PNG with a blue version and a newer modification time must
                       // invalidate and rebuild the retained horizon map on the next interior clearing.
                       const auto oldMtime = std::filesystem::last_write_time(texPath);
                       writeSolidPng(texPath, 20, 30, 220);
                       std::filesystem::last_write_time(texPath, oldMtime + std::chrono::seconds(2));

                       const std::array interiorCut2{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 12.0f } };
                       ASSERT_TRUE(centre->SetForestClearings(interiorCut2));
                       ASSERT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false));
                       const auto horizonBlue = canopy.Find(tile->GetTerrainData().get());
                       ASSERT_TRUE(horizonBlue);
                       EXPECT_NE(horizonBlue, horizonGreen);
                       const auto bluePx = readPixel(horizonBlue, crown->x, crown->y);
                       EXPECT_GT(bluePx[3], 0u);
                       EXPECT_GT(bluePx[2], bluePx[1] + 30u); });
    }

    // A deferred atlas keeps the tint it was baked with (UseOverrideTint). When the new
    // layer tint zeroes a channel, the central map keeps half of that channel through
    // the clamped relative instance tint, as the impostor shader draws it. The horizon
    // map has no instances: it must apply the same share, not the full baked channel.
    TEST_F(ForestContract, CanopyHorizonKeepsTheCentralShareOfAZeroedChannelUnderABakedTint)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-horizon-baked-tint"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));
        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };

        auto tile = Ref<TerrainTile>::Create();
        tile->WorldOrigin = { -128.0f, 0.0f, 0.0f };
        tile->CreateFlat(65u, 0.5f);
        TArray<Ref<TerrainTile>> tiles;
        tiles.Add(tile);

        // Premultiplied green summed over the map: the coverage is the same for both
        // tints, so the ratio of the sums is the green share.
        auto sumGreen = [](const Ref<Texture2D>& texture) -> f64
        {
            TArray64<u8> pixels;
            if (!texture || !texture->GetData(pixels))
                return 0.0;
            f64 sum = 0.0;
            for (i64 i = 1; i < pixels.Num(); i += 4)
                sum += pixels[i];
            return sum;
        };

        CanopyLayerTextureSource source;
        source.Mode = CanopyTextureSourceMode::UseOverride;
        source.OverrideMean = glm::vec4(0.1f, 0.8f, 0.1f, 1.0f);
        source.UseOverrideTint = true;
        source.OverrideTint = glm::vec3(1.0f);
        const std::array<CanopyLayerTextureSource, 1> sources{ source };

        RunInFrame([&]()
                   {
                       auto greens = [&](const glm::vec3& layerTint) -> std::pair<f64, f64>
                       {
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = layerTint;
                           layers.Add(layer);
                           ForestCanopy canopy;
                           const auto trees = PlaceContractForest(*centre, layers, dimensions);
                           EXPECT_TRUE(canopy.Prepare(*centre, dimensions, layers, trees, tiles, false, sources));
                           return { sumGreen(canopy.Find(centre.get())), sumGreen(canopy.Find(tile->GetTerrainData().get())) };
                       };
                       const auto [centreFull, horizonFull] = greens(glm::vec3(1.0f));
                       ASSERT_GT(centreFull, 0.0) << "the central map has no green crowns";
                       ASSERT_GT(horizonFull, 0.0) << "the horizon map has no green crowns";
                       const auto [centreZeroed, horizonZeroed] = greens(glm::vec3(1.0f, 0.0f, 1.0f));
                       const f64 centreShare = centreZeroed / centreFull;
                       const f64 horizonShare = horizonZeroed / horizonFull;
                       EXPECT_NEAR(centreShare, 0.5, 0.05) << "the central map keeps half of a zeroed channel";
                       EXPECT_NEAR(horizonShare, centreShare, 0.05)
                           << "the horizon map must keep the central map's share of the baked green (centre "
                           << centreShare << ", horizon " << horizonShare << ")"; });
    }

    TEST_F(ForestContract, InteriorClearingRetainsCoherentTextureRevisionAcrossCanopyAndResidentTrees)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto dir = TempDir("canopy-coherent-revision");
        auto centre = MakeContractRecipeTerrain(dir);
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        auto writeSolidPng = [&](const std::filesystem::path& path, u8 r, u8 g, u8 b)
        {
            std::array<u8, 4 * 4 * 4> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = 255;
            }
            ASSERT_NE(stbi_write_png(path.string().c_str(), 4, 4, 4, px.data(), 16), 0);
        };

        const auto texPath = dir / "SpeciesBough.png";
        writeSolidPng(texPath, 20, 210, 30);
        std::ofstream(dir / "Species.mtl") << "newmtl SpeciesFoliage\nmap_Kd SpeciesBough.png\n";
        const auto objPath = dir / "Species.obj";
        const auto objV2Path = dir / "SpeciesV2.obj";
        const char* objBody = "mtllib Species.mtl\nusemtl SpeciesFoliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";
        std::ofstream(objPath) << objBody;
        std::ofstream(objV2Path) << objBody;

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        auto layer = MakeContractSpecies(0.02f);
        layer.BaseColor = glm::vec3(1.0f);
        layer.UseAuthoredMesh = true;
        layer.MeshPath = objPath.string();
        layers.Add(layer);

        auto material = Ref<TerrainMaterial>::Create();
        auto renderer = Ref<FoliageRenderer>::Create();
        renderer->SetStreamingEnabled(false);

        auto meanOpaqueRgb = [](const Ref<Texture2D>& texture) -> glm::dvec3
        {
            TArray64<u8> pixels;
            if (!texture || !texture->GetData(pixels))
                return glm::dvec3(0.0);
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (i64 i = 0; i + 3 < pixels.Num(); i += 4)
            {
                if (pixels[i + 3] > 180u)
                {
                    sum.r += pixels[i + 0];
                    sum.g += pixels[i + 1];
                    sum.b += pixels[i + 2];
                    ++count;
                }
            }
            return count > 0 ? sum / static_cast<f64>(count) : glm::dvec3(0.0);
        };

        RunInFrame([&]()
                   {
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreGreen = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreGreen);
                       const glm::dvec3 greenMean = meanOpaqueRgb(centreGreen);
                       EXPECT_GT(greenMean.g, greenMean.b + 30.0);

                       // Replace the PNG on disk with blue at the same path and newer mtime,
                       // then commit an interior clearing. Because FoliageRenderer keeps the
                       // resident green mesh parts, the canopy must retain the same green
                       // texture revision instead of switching to blue while trees stay green.
                       const auto oldMtime = std::filesystem::last_write_time(texPath);
                       writeSolidPng(texPath, 20, 30, 220);
                       std::filesystem::last_write_time(texPath, oldMtime + std::chrono::seconds(2));

                       const std::array interiorCut{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 8.0f } };
                       ASSERT_TRUE(centre->SetForestClearings(interiorCut));
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreAfterCut = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreAfterCut);
                       const glm::dvec3 cutMean = meanOpaqueRgb(centreAfterCut);
                       EXPECT_GT(cutMean.g, cutMean.b + 30.0)
                           << "canopy must stay coherent with retained green mesh textures on interior clearing";

                       // Editing AlphaCutoff on resident textures must recompute from the resident
                       // GPU texture rather than reading the blue disk replacement.
                       layers[0].AlphaCutoff = 0.45f;
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreAfterCutoff = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreAfterCutoff);
                       const glm::dvec3 cutoffMean = meanOpaqueRgb(centreAfterCutoff);
                       EXPECT_GT(cutoffMean.g, cutoffMean.b + 30.0)
                           << "canopy must stay coherent with resident green textures after an AlphaCutoff edit";

                       // Toggling the layer off and back on while disk holds blue must preserve
                       // the cached green revision matching the still-resident GPU textures.
                       layers[0].Enabled = false;
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreDisabled = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreDisabled);
                       EXPECT_NEAR(meanOpaqueRgb(centreDisabled).g, 0.0, 1e-3);

                       layers[0].Enabled = true;
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreReenabled = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreReenabled);
                       const glm::dvec3 reenabledMean = meanOpaqueRgb(centreReenabled);
                       EXPECT_GT(reenabledMean.g, reenabledMean.b + 30.0)
                           << "re-enabling a layer with resident textures must retain its cached green revision";

                       // Reloading the mesh via a path change refreshes both draw textures and canopy together.
                       layers[0].MeshPath = objV2Path.string();
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const auto centreReloaded = renderer->GetCanopy().Find(centre.get());
                       ASSERT_TRUE(centreReloaded);
                       const glm::dvec3 blueMean = meanOpaqueRgb(centreReloaded);
                       EXPECT_GT(blueMean.b, blueMean.g + 30.0)
                           << "coherent mesh reload must update the canopy to the new blue texture revision"; });
    }

    TEST_F(ForestContract, CanopyPreservesFoliagePreferenceRgbReadbackCardEditsImpostorOnlyAndStreamingSync)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto dir = TempDir("canopy-revision-edge-cases");
        auto centre = MakeContractRecipeTerrain(dir);
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        auto writeSolidRgbaPng = [&](const std::filesystem::path& path, u8 r, u8 g, u8 b, u8 a = 255u)
        {
            std::array<u8, 4 * 4 * 4> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = a;
            }
            ASSERT_NE(stbi_write_png(path.string().c_str(), 4, 4, 4, px.data(), 16), 0);
        };
        auto writeSolidRgbPng = [&](const std::filesystem::path& path, u8 r, u8 g, u8 b)
        {
            std::array<u8, 4 * 4 * 3> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 3 + 0] = r;
                px[i * 3 + 1] = g;
                px[i * 3 + 2] = b;
            }
            ASSERT_NE(stbi_write_png(path.string().c_str(), 4, 4, 3, px.data(), 12), 0);
        };
        auto meanOpaqueRgb = [](const Ref<Texture2D>& texture) -> glm::dvec3
        {
            TArray64<u8> pixels;
            if (!texture || !texture->GetData(pixels))
                return glm::dvec3(0.0);
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (i64 i = 0; i + 3 < pixels.Num(); i += 4)
            {
                if (pixels[i + 3] > 180u)
                {
                    sum.r += pixels[i + 0];
                    sum.g += pixels[i + 1];
                    sum.b += pixels[i + 2];
                    ++count;
                }
            }
            return count > 0 ? sum / static_cast<f64>(count) : glm::dvec3(0.0);
        };

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        auto material = Ref<TerrainMaterial>::Create();

        // 1. Eager multipart mesh with Bark first (material name "Bark", neutral filename "Wood.png")
        // and Foliage second ("Needles.png"): editing AlphaCutoff must keep green foliage preference,
        // and editing card AlbedoPath must NOT re-read the modified mesh PNG from disk.
        const auto woodPng = dir / "Wood.png";
        const auto needlesPng = dir / "Needles.png";
        const auto redCardPng = dir / "RedCard.png";
        writeSolidRgbaPng(woodPng, 190, 90, 35);
        writeSolidRgbaPng(needlesPng, 20, 210, 30);
        writeSolidRgbaPng(redCardPng, 220, 30, 30);
        std::ofstream(dir / "BarkFirst.mtl")
            << "newmtl Bark\nmap_Kd Wood.png\n"
            << "newmtl Foliage\nmap_Kd Needles.png\n";
        const auto barkFirstObj = dir / "BarkFirst.obj";
        std::ofstream(barkFirstObj)
            << "mtllib BarkFirst.mtl\n"
            << "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 1 0\nv 1 1 0\nv 0 2 0\n"
            << "vt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\n"
            << "usemtl Bark\nf 1/1/1 2/2/1 3/3/1\n"
            << "usemtl Foliage\nf 4/1/1 5/2/1 6/3/1\n";

        // 2. 3-channel RGB PNG card albedo: editing AlphaCutoff must keep green on OpenGL (3 bpp)
        // and Vulkan (widened 4 bpp) instead of falling back to white.
        const auto rgbGreenCard = dir / "RgbGreenCard.png";
        writeSolidRgbPng(rgbGreenCard, 20, 210, 30);

        // 3. Impostor-only mesh & streaming mesh files.
        const auto impostorTex = dir / "ImpostorLeaf.png";
        writeSolidRgbaPng(impostorTex, 20, 210, 30);
        std::ofstream(dir / "ImpostorOnly.mtl") << "newmtl CanopyLeaf\nmap_Kd ImpostorLeaf.png\n";
        const auto impostorObj = dir / "ImpostorOnly.obj";
        std::ofstream(impostorObj)
            << "mtllib ImpostorOnly.mtl\nusemtl CanopyLeaf\n"
            << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

        const auto streamTex = dir / "StreamLeaf.png";
        writeSolidRgbaPng(streamTex, 20, 210, 30);
        std::ofstream(dir / "StreamTree.mtl") << "newmtl CanopyLeaf\nmap_Kd StreamLeaf.png\n";
        const auto streamObj = dir / "StreamTree.obj";
        std::ofstream(streamObj)
            << "mtllib StreamTree.mtl\nusemtl CanopyLeaf\n"
            << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

        const auto failBakeTex = dir / "FailBakeLeaf.png";
        writeSolidRgbaPng(failBakeTex, 20, 210, 30);
        std::ofstream(dir / "FailBake.mtl") << "newmtl CanopyLeaf\nmap_Kd FailBakeLeaf.png\n";
        const auto failBakeObj = dir / "FailBake.obj";
        std::ofstream(failBakeObj)
            << "mtllib FailBake.mtl\nusemtl CanopyLeaf\n"
            << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

        // 4. Untextured impostor-only mesh: the atlas bakes the card albedo.
        const auto untexturedCardPng = dir / "UntexturedCard.png";
        writeSolidRgbaPng(untexturedCardPng, 20, 210, 30);
        const auto untexturedObj = dir / "Untextured.obj";
        std::ofstream(untexturedObj)
            << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

        RunInFrame([&]()
                   {
                       // Case 1: Eager bark-first mesh -> AlphaCutoff edit -> card AlbedoPath edit.
                       {
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = true;
                           layer.MeshPath = barkFirstObj.string();
                           layers.Add(layer);

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 initialMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(initialMean.g, initialMean.r + 30.0);

                           layers[0].AlphaCutoff = 0.45f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 cutoffMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(cutoffMean.g, cutoffMean.r + 30.0)
                               << "eager bark-first mesh must retain foliage preference across AlphaCutoff edits";

                           const auto oldMtime = std::filesystem::last_write_time(needlesPng);
                           writeSolidRgbaPng(needlesPng, 20, 30, 220);
                           std::filesystem::last_write_time(needlesPng, oldMtime + std::chrono::seconds(2));

                           layers[0].AlbedoPath = redCardPng.string();
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 cardEditMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(cardEditMean.g, cardEditMean.b + 30.0)
                               << "editing card AlbedoPath on a fully textured mesh must not reload mesh texture from disk";
                           EXPECT_GT(cardEditMean.g, cardEditMean.r + 30.0)
                               << "editing card AlbedoPath on a fully textured mesh must keep green mesh parts";
                       }

                       // Case 2: 3-channel RGB PNG card albedo + AlphaCutoff edit.
                       {
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = false;
                           layer.UseImpostor = false;
                           layer.AlbedoPath = rgbGreenCard.string();
                           layers.Add(layer);

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 rgbInitMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(rgbInitMean.g, rgbInitMean.r + 30.0);
                           EXPECT_GT(rgbInitMean.g, rgbInitMean.b + 30.0);

                           layers[0].AlphaCutoff = 0.45f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 rgbCutoffMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(rgbCutoffMean.g, rgbCutoffMean.r + 30.0)
                               << "RGB8 card readback must convert 3-byte texels instead of falling back to white";
                           EXPECT_GT(rgbCutoffMean.g, rgbCutoffMean.b + 30.0);

                           // Past the refusal limit a failed card readback publishes white. A refused
                           // upload of that fallback keeps the exhausted count, so the next attempt
                           // publishes; the fallback is not kept as a measured mean, so a later
                           // rebuild reads the green card again instead of retaining white.
                           struct ReadbackGuard
                           {
                               ~ReadbackGuard() { ForestCanopy::FailResidentReadbacksForTesting({}, 0u); }
                           } readbackGuard;
                           constexpr u32 kReadbackRefusals = 5u; // FoliageRenderer's kCanopyReadbackRefusals
                           // Refused attempts 1-5, the refused upload on 6, the published fallback
                           // on 7: one injected failure is left over.
                           ForestCanopy::FailResidentReadbacksForTesting(rgbGreenCard.filename().string(),
                                                                         kReadbackRefusals + 3u);
                           renderer->RefuseNextCanopyUploadForTesting();
                           layers[0].AlphaCutoff = 0.3f;
                           bool published = false;
                           u32 failuresLeftAtPublish = 0u;
                           // Each refusal backs off 60 calls; 1000 covers the 7 attempts.
                           for (u32 call = 0; call < 1000u && !published; ++call)
                           {
                               published = renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr, true);
                               if (published)
                                   failuresLeftAtPublish = ForestCanopy::GetPendingFailedResidentReadbacksForTesting();
                           }
                           ASSERT_TRUE(published) << "the readback fallback never published";
                           EXPECT_EQ(failuresLeftAtPublish, 1u)
                               << "the attempt after a refused fallback upload must publish the fallback, not "
                                  "restart the readback refusals";
                           const glm::dvec3 fallbackMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(std::min({ fallbackMean.r, fallbackMean.g, fallbackMean.b }), 120.0)
                               << "the fallback published was not white (rgb " << fallbackMean.r << ", "
                               << fallbackMean.g << ", " << fallbackMean.b << ")";
                           EXPECT_LT(std::abs(fallbackMean.g - fallbackMean.r) + std::abs(fallbackMean.g - fallbackMean.b), 30.0)
                               << "the fallback published was not neutral";

                           // The PNG on disk turns blue: only a re-read of the resident card gives green.
                           ForestCanopy::FailResidentReadbacksForTesting({}, 0u);
                           const auto greenMtime = std::filesystem::last_write_time(rgbGreenCard);
                           writeSolidRgbPng(rgbGreenCard, 20, 30, 220);
                           std::filesystem::last_write_time(rgbGreenCard, greenMtime + std::chrono::seconds(2));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 remeasuredMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(remeasuredMean.g, remeasuredMean.r + 30.0)
                               << "a rebuild after a published white fallback must re-read the resident green card (rgb "
                               << remeasuredMean.r << ", " << remeasuredMean.g << ", " << remeasuredMean.b << ")";
                           EXPECT_GT(remeasuredMean.g, remeasuredMean.b + 30.0);
                       }

                       // Case 3: Impostor-only layer resolves MeshPath and retains its baked revision on clearing.
                       {
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = false;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = impostorObj.string();
                           layer.AlbedoPath = redCardPng.string();
                           layers.Add(layer);

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 impInitMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(impInitMean.g, impInitMean.r + 30.0)
                               << "impostor-only layer must resolve MeshPath albedo instead of card AlbedoPath";

                           const auto oldMtime = std::filesystem::last_write_time(impostorTex);
                           writeSolidRgbaPng(impostorTex, 20, 30, 220);
                           std::filesystem::last_write_time(impostorTex, oldMtime + std::chrono::seconds(2));

                           const std::array cut1{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 8.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(cut1));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 impRetainedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(impRetainedMean.g, impRetainedMean.b + 30.0)
                               << "impostor-only layer must retain its baked green revision across interior clearing";

                           // ClearInstances drops the canopy's cached means but keeps the baked atlas,
                           // which still draws green: the rebuilt canopy must not read the blue PNG.
                           renderer->ClearInstances();
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 impClearedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(impClearedMean.g, impClearedMean.b + 30.0)
                               << "after ClearInstances an impostor-only layer must publish its retained atlas's mean";

                           // A re-bake whose readback of the texture it drew fails records no mean.
                           // The re-bake re-imports the model, so it draws the blue PNG now on disk.
                           // Two failures: the bake's and the measurement at publication, which
                           // keeps the resync pending; the resync measures the retained texture.
                           struct ReadbackGuard
                           {
                               ~ReadbackGuard() { ForestCanopy::FailResidentReadbacksForTesting({}, 0u); }
                           } readbackGuard;
                           ForestCanopy::FailResidentReadbacksForTesting(impostorTex.filename().string(), 2u);
                           layers[0].AlphaCutoff = 0.45f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "the cutoff re-bake did not succeed";
                           EXPECT_EQ(ForestCanopy::GetPendingFailedResidentReadbacksForTesting(), 0u)
                               << "the re-bake and its publication did not read back the texture it drew";
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "an atlas mean whose measurement failed must keep a canopy resync pending";
                           (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                              dimensions.y, dimensions.z, nullptr);
                           EXPECT_FALSE(renderer->NeedsCanopyResync()) << "the resync did not measure the retained texture";
                           const glm::dvec3 impReadbackMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(impReadbackMean.b, impReadbackMean.g + 30.0)
                               << "the canopy must carry the re-baked blue atlas's measured mean, not a failed readback's "
                                  "white or the card (rgb "
                               << impReadbackMean.r << ", " << impReadbackMean.g << ", " << impReadbackMean.b << ")";
                           EXPECT_GT(impReadbackMean.b, impReadbackMean.r + 30.0);

                           // The resync recorded the measured mean on the atlas: after the PNG
                           // changes again and ClearInstances drops the canopy's cached means,
                           // the rebuilt canopy still carries the retained atlas's blue.
                           const auto blueMtime = std::filesystem::last_write_time(impostorTex);
                           writeSolidRgbaPng(impostorTex, 220, 210, 30);
                           std::filesystem::last_write_time(impostorTex, blueMtime + std::chrono::seconds(2));
                           renderer->ClearInstances();
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 impRecordedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(impRecordedMean.b, impRecordedMean.g + 30.0)
                               << "the atlas must keep the mean measured after its failed readback (rgb "
                               << impRecordedMean.r << ", " << impRecordedMean.g << ", " << impRecordedMean.b << ")";
                           EXPECT_GT(impRecordedMean.b, impRecordedMean.r + 30.0);

                           // A re-bake leaves its atlas mean pending (the bake's and the publication's
                           // readbacks fail). While the layer draws that atlas, a resync whose
                           // measurement fails again is refused. Once the layer is disabled, neither
                           // the edit nor the resync it leaves pending waits for that measurement.
                           ForestCanopy::FailResidentReadbacksForTesting(impostorTex.filename().string(), 6u);
                           layers[0].AlphaCutoff = 0.5f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_TRUE(renderer->NeedsCanopyResync()) << "the re-bake's atlas mean is not pending";
                           (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                              dimensions.y, dimensions.z, nullptr);
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "a resync must not publish while an enabled layer's atlas mean is unmeasured";
                           layers[0].Enabled = false;
                           EXPECT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true))
                               << "a pending atlas mean must not refuse disabling the layer that drew it";
                           if (renderer->NeedsCanopyResync())
                               (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                  dimensions.y, dimensions.z, nullptr);
                           EXPECT_FALSE(renderer->NeedsCanopyResync())
                               << "a pending atlas mean of a disabled layer must not hold the canopy resync";
                       }

                       // Case 4: Streaming unadmitted -> promoted (converges to admitted revision) ->
                       // evicted with pinned impostor (retains impostor revision on clearing).
                       {
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(true);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = true;
                           layer.MeshViewDistance = 200.0f;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = streamObj.string();
                           layer.AlbedoPath = redCardPng.string();
                           layers.Add(layer);

                           // Before streaming admits the optional mesh, the layer publishes its red pinned card
                           // without decoding the unadmitted green mesh texture from disk.
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 unadmittedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(unadmittedMean.r, unadmittedMean.g + 30.0)
                               << "unadmitted streamed mesh must use pinned card color rather than decoding optional mesh";

                           // Edit disk PNG from green to blue BEFORE streaming decodes it, then promote streaming.
                           const auto oldMtime = std::filesystem::last_write_time(streamTex);
                           writeSolidRgbaPng(streamTex, 20, 30, 220);
                           std::filesystem::last_write_time(streamTex, oldMtime + std::chrono::seconds(2));

                           const glm::vec3 nearCam(64.0f, 750.0f, 64.0f);
                           const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                           bool promoted = false;
                           while (std::chrono::steady_clock::now() < deadline)
                           {
                               if (renderer->UpdateStreamingResidency(layers, nearCam))
                                   renderer->RefreshStreamingRepresentations(layers);
                               if (renderer->GetStreamingStats().ResidentLayers > 0u)
                               {
                                   promoted = true;
                                   break;
                               }
                               std::this_thread::sleep_for(std::chrono::milliseconds(5));
                           }
                           ASSERT_TRUE(promoted) << "streaming did not admit optional mesh within 10s";
                           EXPECT_TRUE(renderer->NeedsCanopyResync());

                           // A clearing whose rebuild is refused keeps the published trees, so the
                           // pending texture resync must not publish a canopy cut by that clearing.
                           renderer->RefuseNextCanopyUploadForTesting();
                           const std::array refusedCut{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 16.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(refusedCut));
                           EXPECT_FALSE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                 dimensions.y, dimensions.z, nullptr, true));
                           EXPECT_FALSE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                     dimensions.y, dimensions.z, nullptr))
                               << "a resync must not regenerate the canopy from a clearing whose rebuild was refused";
                           EXPECT_TRUE(renderer->NeedsCanopyResync());
                           // The retried rebuild publishes the clearing with its trees and canopy.
                           bool refusedCutPublished = false;
                           for (u32 attempt = 0; attempt <= 60u && !refusedCutPublished; ++attempt)
                               refusedCutPublished = renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                              dimensions.y, dimensions.z, nullptr, true);
                           ASSERT_TRUE(refusedCutPublished) << "the refused clearing was not retried after its backoff";
                           if (renderer->NeedsCanopyResync())
                               (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                  dimensions.y, dimensions.z, nullptr);
                           EXPECT_FALSE(renderer->NeedsCanopyResync());
                           const glm::dvec3 promotedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(promotedMean.b, promotedMean.g + 30.0)
                               << "canopy must converge to the admitted blue streamed mesh revision";
                           EXPECT_GT(promotedMean.b, promotedMean.r + 30.0);

                           // Evict mesh detail by moving the camera far away; the pinned blue impostor remains.
                           const glm::vec3 farCam(5000.0f, 750.0f, 5000.0f);
                           ASSERT_TRUE(renderer->UpdateStreamingResidency(layers, farCam));
                           renderer->RefreshStreamingRepresentations(layers);
                           ASSERT_EQ(renderer->GetStreamingStats().ResidentLayers, 0u);

                           // Replace disk PNG with green and request an interior clearing: canopy must
                           // retain the blue revision of the pinned impostor rather than reading green from disk.
                           const auto blueMtime = std::filesystem::last_write_time(streamTex);
                           writeSolidRgbaPng(streamTex, 20, 210, 30);
                           std::filesystem::last_write_time(streamTex, blueMtime + std::chrono::seconds(2));

                           const std::array cut2{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 12.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(cut2));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 evictedPinnedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(evictedPinnedMean.b, evictedPinnedMean.g + 30.0)
                               << "evicted streamed mesh with retained pinned impostor must keep the impostor's blue revision";

                           // Re-admit the green mesh while the pinned impostor stays blue, then evict again:
                           // while resident the canopy uses green; after second eviction it must return to
                           // the retained blue impostor's baked revision rather than sticking on green.
                           const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                           bool readmitted = false;
                           while (std::chrono::steady_clock::now() < deadline2)
                           {
                               if (renderer->UpdateStreamingResidency(layers, nearCam))
                                   renderer->RefreshStreamingRepresentations(layers);
                               if (renderer->GetStreamingStats().ResidentLayers > 0u)
                               {
                                   readmitted = true;
                                   break;
                               }
                               std::this_thread::sleep_for(std::chrono::milliseconds(5));
                           }
                           ASSERT_TRUE(readmitted) << "streaming did not re-admit optional mesh within 10s";
                           EXPECT_TRUE(renderer->NeedsCanopyResync());
                           ASSERT_TRUE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr));
                           const glm::dvec3 readmittedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(readmittedMean.g, readmittedMean.b + 30.0)
                               << "re-admitted green streamed mesh must update canopy to green";

                           ASSERT_TRUE(renderer->UpdateStreamingResidency(layers, farCam));
                           renderer->RefreshStreamingRepresentations(layers);
                           ASSERT_EQ(renderer->GetStreamingStats().ResidentLayers, 0u);
                           EXPECT_TRUE(renderer->NeedsCanopyResync());
                           ASSERT_TRUE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr));
                           const glm::dvec3 reevictedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(reevictedMean.b, reevictedMean.g + 30.0)
                               << "second eviction with retained blue impostor must restore the impostor's blue canopy revision";
                       }

                       // Case 5: the canopy is prepared before staging bakes the impostor. A first
                       // bake that fails draws the red card, so the canopy must follow it rather than
                       // the green mesh; a failed retry keeps the card mean; a successful retry
                       // returns the canopy to the green mesh.
                       {
                           struct FailGuard
                           {
                               ~FailGuard() { ImpostorBakerTestHooks::SetFailNextMipGeneration(0u); }
                           } failGuard;
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = false;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = failBakeObj.string();
                           layer.AlbedoPath = redCardPng.string();
                           layers.Add(layer);

                           ImpostorBakerTestHooks::SetFailNextMipGeneration(1u);
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_EQ(ImpostorBakerTestHooks::GetPendingFailNextMipGeneration(), 0u)
                               << "the first impostor bake did not run";
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "a failed first bake must request a canopy resync from the drawn card";
                           // A refused resync stays pending and is retried after a bounded delay,
                           // not regenerated and re-baked on every frame.
                           renderer->RefuseNextCanopyUploadForTesting();
                           EXPECT_FALSE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                     dimensions.y, dimensions.z, nullptr));
                           EXPECT_TRUE(renderer->NeedsCanopyResync()) << "a refused resync must stay pending";
                           u32 deferredFrames = 0;
                           while (deferredFrames < 120u &&
                                  !renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr))
                               ++deferredFrames;
                           EXPECT_EQ(deferredFrames, 60u) << "a failed resync must wait 60 frames before retrying";
                           EXPECT_FALSE(renderer->NeedsCanopyResync());
                           const glm::dvec3 failedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(failedMean.r, failedMean.g + 30.0)
                               << "a failed first bake draws the red card, so the canopy must be red";

                           ImpostorBakerTestHooks::SetFailNextMipGeneration(1u);
                           const std::array cut3{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 6.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(cut3));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_EQ(ImpostorBakerTestHooks::GetPendingFailNextMipGeneration(), 0u)
                               << "the retried impostor bake did not run";
                           EXPECT_FALSE(renderer->NeedsCanopyResync());
                           const glm::dvec3 retainedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(retainedMean.r, retainedMean.g + 30.0)
                               << "a failed retry must retain the card mean, not a mesh mean cached before the bake";

                           // ClearInstances drops the canopy's cached means but keeps the layers: a
                           // card mean that is no longer cached must be recomputed, not read from the mesh.
                           renderer->ClearInstances();
                           ImpostorBakerTestHooks::SetFailNextMipGeneration(1u);
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_EQ(ImpostorBakerTestHooks::GetPendingFailNextMipGeneration(), 0u)
                               << "the impostor bake after ClearInstances did not run";
                           EXPECT_FALSE(renderer->NeedsCanopyResync());
                           const glm::dvec3 clearedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(clearedMean.r, clearedMean.g + 30.0)
                               << "after ClearInstances a failed bake must still publish the card mean";

                           const std::array cut4{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 10.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(cut4));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "a successful retry must request a canopy resync from the baked mesh";
                           ASSERT_TRUE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr));
                           const glm::dvec3 bakedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(bakedMean.g, bakedMean.r + 30.0)
                               << "after a successful retry the impostor draws the green mesh, so the canopy must be green";
                       }

                       // Case 6: an untextured impostor-only mesh bakes its card. The card PNG turns
                       // blue on disk at the same path, so the resident card stays green; a cutoff
                       // edit re-bakes from that resident card after the canopy source was chosen.
                       // The canopy must end on the atlas's green, not the blue file.
                       {
                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = false;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = untexturedObj.string();
                           layer.AlbedoPath = untexturedCardPng.string();
                           layers.Add(layer);

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           if (renderer->NeedsCanopyResync())
                               (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                  dimensions.y, dimensions.z, nullptr);
                           const glm::dvec3 untexturedInitMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(untexturedInitMean.g, untexturedInitMean.b + 30.0);

                           const auto oldMtime = std::filesystem::last_write_time(untexturedCardPng);
                           writeSolidRgbaPng(untexturedCardPng, 20, 30, 220);
                           std::filesystem::last_write_time(untexturedCardPng, oldMtime + std::chrono::seconds(2));

                           layers[0].AlphaCutoff = 0.45f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           // A failed re-bake would draw the card and resync through the card
                           // fallback instead: the case is about a re-bake that succeeded.
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "the cutoff re-bake did not succeed";
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "a re-bake that drew the resident card must correct a canopy read from disk";
                           ASSERT_TRUE(renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr));
                           EXPECT_FALSE(renderer->NeedsCanopyResync());
                           const glm::dvec3 untexturedRebakedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(untexturedRebakedMean.g, untexturedRebakedMean.b + 30.0)
                               << "the re-baked atlas draws the resident green card, so the canopy must be green";

                           // The resynced canopy publishes the recorded mean: no further resync.
                           const std::array cut5{ ForestCorridor{ { 48.0f, 48.0f }, { 80.0f, 80.0f }, 4.0f } };
                           ASSERT_TRUE(centre->SetForestClearings(cut5));
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr);
                           EXPECT_FALSE(renderer->NeedsCanopyResync())
                               << "a canopy on the recorded atlas mean must not resync again";
                       }

                       // Case 7: a streamed untextured mesh bakes its atlas from the green card and
                       // records no atlas mean. The mesh file then gains a blue texture at the same
                       // path: the re-admitted mesh publishes blue while the unchanged bake key keeps
                       // the green atlas. Evicting it again must return the canopy to the atlas's green.
                       {
                           const auto lateCardPng = dir / "LateCard.png";
                           writeSolidRgbaPng(lateCardPng, 20, 210, 30);
                           const auto lateTex = dir / "LateBlue.png";
                           writeSolidRgbaPng(lateTex, 20, 30, 220);
                           const auto lateObj = dir / "LateTextured.obj";
                           std::ofstream(lateObj)
                               << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(true);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = true;
                           layer.MeshViewDistance = 200.0f;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = lateObj.string();
                           layer.AlbedoPath = lateCardPng.string();
                           layers.Add(layer);
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));

                           const glm::vec3 nearCam(64.0f, 750.0f, 64.0f);
                           const glm::vec3 farCam(5000.0f, 750.0f, 5000.0f);
                           auto admit = [&]() -> bool
                           {
                               const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                               while (std::chrono::steady_clock::now() < deadline)
                               {
                                   if (renderer->UpdateStreamingResidency(layers, nearCam))
                                       renderer->RefreshStreamingRepresentations(layers);
                                   if (renderer->GetStreamingStats().ResidentLayers > 0u)
                                       return true;
                                   std::this_thread::sleep_for(std::chrono::milliseconds(5));
                               }
                               return false;
                           };
                           auto evict = [&]()
                           {
                               ASSERT_TRUE(renderer->UpdateStreamingResidency(layers, farCam));
                               renderer->RefreshStreamingRepresentations(layers);
                               ASSERT_EQ(renderer->GetStreamingStats().ResidentLayers, 0u);
                           };
                           // SyncCanopyIfNeeded reports a changed surface, not success.
                           auto sync = [&]()
                           {
                               if (renderer->NeedsCanopyResync())
                                   (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                      dimensions.y, dimensions.z, nullptr);
                               ASSERT_FALSE(renderer->NeedsCanopyResync()) << "the canopy resync did not run";
                           };

                           ASSERT_TRUE(admit()) << "streaming did not admit the untextured mesh within 10s";
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "the upload did not bake the atlas";
                           sync();
                           const glm::dvec3 cardMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(cardMean.g, cardMean.b + 30.0) << "an untextured mesh draws the green card";
                           evict();
                           sync();

                           std::ofstream(dir / "LateTextured.mtl") << "newmtl CanopyLeaf\nmap_Kd LateBlue.png\n";
                           std::ofstream(lateObj)
                               << "mtllib LateTextured.mtl\nusemtl CanopyLeaf\n"
                               << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";
                           ASSERT_TRUE(admit()) << "streaming did not re-admit the textured mesh within 10s";
                           EXPECT_TRUE(renderer->NeedsCanopyResync());
                           sync();
                           const glm::dvec3 texturedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(texturedMean.b, texturedMean.g + 30.0) << "the re-admitted mesh draws its blue texture";

                           evict();
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "evicting a mesh whose mean the card-baked atlas does not carry must resync";
                           sync();
                           const glm::dvec3 atlasMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(atlasMean.g, atlasMean.b + 30.0)
                               << "after eviction the canopy must follow the green card-baked atlas, not the evicted blue mesh";

                           // A resident mesh whose band is edited to 0 never draws: the layer draws
                           // its green atlas, so the canopy must not keep the blue mesh mean.
                           ASSERT_TRUE(admit()) << "streaming did not re-admit the textured mesh within 10s";
                           sync();
                           const glm::dvec3 residentMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           ASSERT_GT(residentMean.b, residentMean.g + 30.0) << "the re-admitted mesh draws its blue texture";
                           layers[0].MeshViewDistance = 0.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 hiddenBandMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(hiddenBandMean.g, hiddenBandMean.b + 30.0)
                               << "a resident mesh with no band draws its green atlas, not the blue mesh (rgb "
                               << hiddenBandMean.r << ", " << hiddenBandMean.g << ", " << hiddenBandMean.b << ")";

                           // Restoring the band draws the mesh again: the atlas mean published
                           // meanwhile is not the mesh's.
                           layers[0].MeshViewDistance = 200.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const glm::dvec3 restoredMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(restoredMean.b, restoredMean.g + 30.0)
                               << "a restored mesh band draws the blue mesh, not the atlas mean (rgb " << restoredMean.r
                               << ", " << restoredMean.g << ", " << restoredMean.b << ")";

                           // With no band again, a resolution edit publishes the drawn green
                           // atlas's mean before staging re-bakes the atlas from the resident blue
                           // mesh: publication requests a resync. The mesh is evicted before that
                           // resync runs, and eviction keeps the revision (the mesh and the new atlas
                           // are both blue): the canopy must not retain the old atlas's green.
                           layers[0].MeshViewDistance = 0.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           layers[0].ImpostorAtlasResolution = 64;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "staging did not re-bake the atlas";
                           EXPECT_TRUE(renderer->NeedsCanopyResync())
                               << "a hidden-band atlas re-baked after its source was chosen must resync";
                           evict();
                           sync();
                           const glm::dvec3 evictedRebakeMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(evictedRebakeMean.b, evictedRebakeMean.g + 30.0)
                               << "after eviction the canopy must follow the blue re-baked atlas, not the old green atlas (rgb "
                               << evictedRebakeMean.r << ", " << evictedRebakeMean.g << ", " << evictedRebakeMean.b << ")";

                           // A second re-bake from the re-admitted blue mesh: the drawn blue atlas's
                           // mean published before the bake is already the new atlas's, so nothing resyncs.
                           layers[0].MeshViewDistance = 200.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_TRUE(admit()) << "streaming did not re-admit the textured mesh within 10s";
                           sync();
                           layers[0].MeshViewDistance = 0.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           sync();
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr);
                           const u32 widthBefore = renderer->GetImpostorAtlas(0)->Albedo->GetWidth();
                           // 4 frames per axis clamp the layout to at least 64 px: grow it instead.
                           layers[0].ImpostorAtlasResolution = 256;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "staging dropped the atlas";
                           ASSERT_NE(renderer->GetImpostorAtlas(0)->Albedo->GetWidth(), widthBefore)
                               << "staging did not re-bake the atlas at the new resolution";
                           EXPECT_FALSE(renderer->NeedsCanopyResync())
                               << "a re-bake whose atlas mean matches the published one must not resync";
                           const glm::dvec3 rebakedAgainMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(rebakedAgainMean.b, rebakedAgainMean.g + 30.0)
                               << "before the second re-bake the layer drew the blue atlas, not the card (rgb "
                               << rebakedAgainMean.r << ", " << rebakedAgainMean.g << ", " << rebakedAgainMean.b << ")";
                       }

                       // Case 8: streaming adopts an eager mesh with an RGB8 albedo. With no mesh
                       // band the layer draws its green atlas. A cutoff edit cannot re-bake it yet:
                       // staging replaces only RGBA8 part textures, and the streamed mip update
                       // runs later in UpdateStreamingResidency. The renderer keeps drawing the
                       // green atlas, so the canopy must not switch to the red card.
                       {
                           const auto rgbLeafPng = dir / "RgbLeaf.png";
                           writeSolidRgbPng(rgbLeafPng, 20, 210, 30);
                           std::ofstream(dir / "RgbTree.mtl") << "newmtl CanopyLeaf\nmap_Kd RgbLeaf.png\n";
                           const auto rgbObj = dir / "RgbTree.obj";
                           std::ofstream(rgbObj)
                               << "mtllib RgbTree.mtl\nusemtl CanopyLeaf\n"
                               << "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

                           auto renderer = Ref<FoliageRenderer>::Create();
                           renderer->SetStreamingEnabled(false);
                           TArray<FoliageLayer> layers;
                           auto layer = MakeContractSpecies(0.02f);
                           layer.BaseColor = glm::vec3(1.0f);
                           layer.UseAuthoredMesh = true;
                           layer.MeshViewDistance = 200.0f;
                           layer.UseImpostor = true;
                           layer.ImpostorFramesPerAxis = 4;
                           layer.ImpostorAtlasResolution = 128;
                           layer.MeshPath = rgbObj.string();
                           layer.AlbedoPath = redCardPng.string();
                           layers.Add(layer);
                           auto sync = [&]()
                           {
                               if (renderer->NeedsCanopyResync())
                                   (void)renderer->SyncCanopyIfNeeded(layers, *centre, material.get(), dimensions.x,
                                                                      dimensions.y, dimensions.z, nullptr);
                               ASSERT_FALSE(renderer->NeedsCanopyResync()) << "the canopy resync did not run";
                           };

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr) << "the eager bake did not succeed";
                           sync();
                           const glm::dvec3 eagerMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           ASSERT_GT(eagerMean.g, eagerMean.r + 30.0) << "the eager RGB8 mesh draws green";

                           renderer->SetStreamingEnabled(true);
                           layers[0].MeshViewDistance = 0.0f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           sync();
                           const auto* bakedAtlas = renderer->GetImpostorAtlas(0);
                           ASSERT_NE(bakedAtlas, nullptr) << "the adopted mesh lost its atlas";
                           const Texture2D* bakedAlbedo = bakedAtlas->Albedo.Raw();
                           const glm::dvec3 hiddenMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           ASSERT_GT(hiddenMean.g, hiddenMean.r + 30.0) << "a hidden mesh band draws the green atlas";

                           layers[0].AlphaCutoff = 0.45f;
                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const auto* deferredAtlas = renderer->GetImpostorAtlas(0);
                           ASSERT_NE(deferredAtlas, nullptr) << "the cutoff edit dropped the drawn atlas";
                           ASSERT_EQ(deferredAtlas->Albedo.Raw(), bakedAlbedo)
                               << "the cutoff edit re-baked the atlas: the case needs a deferred re-bake";
                           EXPECT_FALSE(renderer->NeedsCanopyResync())
                               << "the canopy already carries the drawn atlas's mean: nothing to resync";
                           sync();
                           const glm::dvec3 deferredMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                           EXPECT_GT(deferredMean.g, deferredMean.r + 30.0)
                               << "while its re-bake is deferred the green atlas is drawn, so the canopy must not "
                                  "switch to the red card (rgb "
                               << deferredMean.r << ", " << deferredMean.g << ", " << deferredMean.b << ")";

                           // Tint edits beside the deferred cutoff edit, one that zeroes a channel:
                           // the drawn atlas keeps the tint it was baked with, so the canopy keeps
                           // its green rather than taking the new tint's green. The impostor shader
                           // and the canopy bake both scale by clamp(instance / BaseColor, 0.5, 1.5):
                           // a zeroed channel draws the atlas's green at half strength, not at zero.
                           for (const f32 green : { 0.25f, 0.0f })
                           {
                               const f64 drawnShare = green > 0.0f ? 1.0 : 0.5;
                               layers[0].BaseColor = glm::vec3(1.0f, green, 1.0f);
                               ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                    dimensions.y, dimensions.z, nullptr, true));
                               ASSERT_NE(renderer->GetImpostorAtlas(0), nullptr);
                               ASSERT_EQ(renderer->GetImpostorAtlas(0)->Albedo.Raw(), bakedAlbedo)
                                   << "the tint edit re-baked the atlas: the case needs a deferred re-bake";
                               EXPECT_FALSE(renderer->NeedsCanopyResync())
                                   << "the canopy already carries the drawn atlas's baked tint: nothing to resync";
                               sync();
                               const glm::dvec3 tintedMean = meanOpaqueRgb(renderer->GetCanopy().Find(centre.get()));
                               EXPECT_NEAR(tintedMean.g, deferredMean.g * drawnShare, deferredMean.g * 0.15)
                                   << "a deferred atlas draws its baked tint, so the canopy must keep its drawn green at tint g "
                                   << green << " (rgb " << tintedMean.r << ", " << tintedMean.g << ", " << tintedMean.b << ")";
                               EXPECT_GT(tintedMean.g, tintedMean.r + 30.0);
                           }
                       } });
    }

    TEST_F(ForestContract, CanopyReliefProductionShaderDirectionAndScaleInvariance)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct RestoreRenderer
        {
            RendererSettings Settings = Renderer3D::GetRendererSettings();
            PostProcessSettings Post = Renderer3D::GetPostProcessSettings();
            u32 PrevWidth = 64u;
            u32 PrevHeight = 64u;
            ~RestoreRenderer()
            {
                Renderer3D::GetPostProcessSettings() = Post;
                Renderer3D::GetRendererSettings() = Settings;
                Renderer3D::ApplyRendererSettings();
                Renderer3D::OnWindowResize(PrevWidth, PrevHeight);
            }
        } rendererRestore{ Renderer3D::GetRendererSettings(), Renderer3D::GetPostProcessSettings(), RenderWidth(), RenderHeight() };

        auto& rs = Renderer3D::GetRendererSettings();
        rs.Path = RenderingPath::Deferred;
        rs.ShowGrid = false;
        rs.Deferred.MSAASampleCount = 1;
        auto& post = Renderer3D::GetPostProcessSettings();
        post.TAAEnabled = false;
        post.Upscale = UpscaleMode::Off;
        Renderer3D::ApplyRendererSettings();

        constexpr u32 kProbeSize = 256u;
        constexpr f32 kExtent = 64.0f;
        const auto dir = TempDir("canopy-relief-gpu-probe");

        // Flat recipe terrain with a sharp +U coverage step near x = 32 m (left half cleared,
        // right half densely forested). A 1 m slant over 64 m (~0.9 deg, |n.z| < 0.01) sweeps
        // the edge across ~3.5 screen pixels of fractional phase so it never lands wholly on
        // the sub-pixel boundary between adjacent viewport columns. Because the terrain is flat
        // and has no splatmap or snow, any normal tilt away from +Y in GBufferNormal comes
        // solely from oloTerrainApplyMacroMap in Terrain_GBuffer.glsl / TerrainLayerSampling.glsl.
        auto terrainData = MakeContractRecipeTerrain(dir);
        ASSERT_TRUE(terrainData && terrainData->GetRecipe() && terrainData->GetRecipe()->Forest);
        ASSERT_TRUE(terrainData->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 0.0f }));
        const std::array leftClear{ ForestCorridor{ { 0.0f, 0.0f }, { 1.0f, kExtent }, kExtent } };
        ASSERT_TRUE(terrainData->SetForestClearings(leftClear));

        Ref<Scene> scene = Scene::Create();
        scene->SetIs3DModeEnabled(true);
        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetCameraFrustumsVisible(false);
        scene->SetRenderingEnabled(true);
        scene->OnViewportResize(kProbeSize, kProbeSize);
        Renderer3D::OnWindowResize(kProbeSize, kProbeSize);

        Entity terrainEntity = scene->CreateEntity("ProbeTerrain");
        auto& terrainComp = terrainEntity.AddComponent<TerrainComponent>();
        terrainComp.m_TerrainData = terrainData;
        terrainComp.m_WorldSizeX = kExtent;
        terrainComp.m_WorldSizeZ = kExtent;
        terrainComp.m_HeightScale = 2.0f;
        terrainComp.m_TessellationEnabled = false;
        terrainComp.m_CollisionEnabled = false;
        terrainComp.m_NeedsRebuild = true;

        auto& foliageComp = terrainEntity.AddComponent<FoliageComponent>();
        foliageComp.m_Enabled = true;
        auto layer = MakeContractSpecies(0.25f);
        layer.MinHeight = 14.0f;
        layer.MaxHeight = 14.0f;
        layer.MinScale = 1.2f;
        layer.MaxScale = 1.2f;
        layer.UseAuthoredMesh = false;
        layer.MeshPath = {};
        layer.AlbedoPath = {};
        // Keep fade = 1.0 at both 90 m (scale 1.0) and 9 m (scale 0.1) while keeping
        // individual foliage cards culled so only the terrain canopy surface renders.
        layer.FadeStartDistance = 0.5f;
        layer.ViewDistance = 1.5f;
        foliageComp.m_Layers.Add(layer);

        auto octDecodeGB = [](const glm::vec2 enc) -> glm::vec3
        {
            glm::vec3 n(enc.x, enc.y, 1.0f - std::abs(enc.x) - std::abs(enc.y));
            if (n.z < 0.0f)
            {
                const f32 nx = n.x;
                const f32 ny = n.y;
                n.x = (1.0f - std::abs(ny)) * (nx >= 0.0f ? 1.0f : -1.0f);
                n.y = (1.0f - std::abs(nx)) * (ny >= 0.0f ? 1.0f : -1.0f);
            }
            return glm::normalize(n);
        };

        EditorCamera camera(45.0f, 1.0f, 0.25f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kProbeSize), static_cast<f32>(kProbeSize));

        auto waitForCanopyReady = [&]() -> bool
        {
            for (u32 tick = 0u; tick < 240u; ++tick)
            {
                RunEditorFramesOn(*scene, camera, 1u);
                if (foliageComp.m_Renderer && !foliageComp.m_Renderer->IsRebuilding() &&
                    foliageComp.m_Renderer->GetCanopy().Find(terrainData.get()) != nullptr)
                {
                    return true;
                }
            }
            return false;
        };

        auto captureMeanTiltedNormal = [&](const glm::vec3& eulerRad, const glm::vec3& scale,
                                           const glm::vec3& camEye, u32& outTiltedCount) -> glm::vec3
        {
            auto& tx = terrainEntity.GetComponent<TransformComponent>();
            tx.Translation = glm::vec3(0.0f);
            tx.SetRotationEuler(eulerRad);
            tx.Scale = scale;
            camera.SetPose(camEye, 0.0f, glm::radians(89.0f));
            EXPECT_TRUE(waitForCanopyReady()) << "canopy texture was not uploaded within 240 frames";
            RunEditorFramesOn(*scene, camera, 2u);

            RenderGraph* graph = const_cast<RenderGraph*>(RenderGraphDebugRuntime::GetActiveGraph().Raw());
            EXPECT_NE(graph, nullptr);
            if (!graph)
                return glm::vec3(0.0f, 1.0f, 0.0f);

            RenderGraphPassSnapshot snapshot;
            TDoubleLinkedList<RenderGraphPassSnapshot::Request> requests;
            requests.AddTail(RenderGraphPassSnapshot::Request("GBufferNormal", [graph]()
                                                              { return graph->ResolveTextureHandle(graph->GetTextureHandle("GBufferNormal")); }));
            snapshot.Arm(graph, "DeferredLightingPass", std::move(requests));
            RunEditorFramesOn(*scene, camera, 1u);

            glm::dvec3 sum(0.0);
            u32 count = 0;
            if (snapshot.GetResults().Num() == 1 && snapshot.GetResults()[0].Captured)
            {
                const auto& res = snapshot.GetResults()[0];
                std::vector<f32> rgba(static_cast<sizet>(res.Width) * res.Height * 4u, 0.0f);
                const bool readOk = RenderCommand::ReadTextureImage(res.Handle, 0u, RHI::Format::RGBA32Float,
                                                                    rgba.size() * sizeof(f32), rgba.data());
                EXPECT_TRUE(readOk);
                if (readOk)
                {
                    // Sample the central 60% of the viewport so only the +U clearing edge
                    // inside the terrain contributes (excluding the outer terrain boundary).
                    const u32 x0 = res.Width / 5u;
                    const u32 x1 = res.Width - x0;
                    const u32 y0 = res.Height / 5u;
                    const u32 y1 = res.Height - y0;
                    for (u32 y = y0; y < y1; ++y)
                    {
                        for (u32 x = x0; x < x1; ++x)
                        {
                            const sizet idx = (static_cast<sizet>(y) * res.Width + x) * 4u;
                            const f32 ex = rgba[idx + 0u];
                            const f32 ey = rgba[idx + 1u];
                            if (!std::isfinite(ex) || !std::isfinite(ey))
                                continue;
                            const glm::vec3 n = octDecodeGB(glm::vec2(ex, ey));
                            if (n.y < 0.995f)
                            {
                                sum += glm::dvec3(n);
                                ++count;
                            }
                        }
                    }
                }
            }
            snapshot.Disarm();
            snapshot.ReleaseScratch();
            outTiltedCount = count;
            return count > 0u ? glm::normalize(glm::vec3(sum / static_cast<f64>(count))) : glm::vec3(0.0f, 1.0f, 0.0f);
        };

        // 1. Identity transform: +U coverage increase tilts production shader normal toward -X.
        u32 idCount = 0;
        const glm::vec3 idNormal = captureMeanTiltedNormal(glm::vec3(0.0f), glm::vec3(1.0f),
                                                           glm::vec3(32.0f, 91.0f, 32.0f), idCount);
        ASSERT_GT(idCount, 20u);
        EXPECT_LT(idNormal.x, -0.15f);
        EXPECT_LT(std::abs(idNormal.z), 0.12f);

        // 2. Uniform 0.1x scale (camera distance scaled equally so UV derivatives match):
        // normal tilt must match identity instead of blowing up by 10x via inverse scale.
        u32 scaledCount = 0;
        const glm::vec3 scaledNormal = captureMeanTiltedNormal(glm::vec3(0.0f), glm::vec3(0.1f),
                                                               glm::vec3(3.2f, 9.1f, 3.2f), scaledCount);
        ASSERT_GT(scaledCount, 20u);
        EXPECT_NEAR(scaledNormal.x, idNormal.x, 0.06f);
        EXPECT_NEAR(scaledNormal.y, idNormal.y, 0.06f);
        EXPECT_LT(std::abs(scaledNormal.z), 0.12f);

        // 3. +90-degree yaw around +Y maps local +X to world -Z, so local -X relief tilts toward +Z.
        u32 yawCount = 0;
        const glm::vec3 yawNormal = captureMeanTiltedNormal(glm::vec3(0.0f, glm::half_pi<f32>(), 0.0f), glm::vec3(1.0f),
                                                            glm::vec3(32.0f, 91.0f, -32.0f), yawCount);
        ASSERT_GT(yawCount, 20u);
        EXPECT_LT(std::abs(yawNormal.x), 0.12f);
        EXPECT_GT(yawNormal.z, 0.15f);
        EXPECT_NEAR(yawNormal.z, -idNormal.x, 0.06f);

        // 4. Forward path (Terrain_PBR.glsl): verify the same +U clearing edge catches more
        // directional light when lit from -X (rays travelling +X) than from +X (rays travelling -X).
        Entity sun = scene->CreateEntity("ProbeSun");
        auto& light = sun.AddComponent<DirectionalLightComponent>();
        light.m_Intensity = 3.0f;
        light.m_CastShadows = false;

        rs.Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        auto& tx = terrainEntity.GetComponent<TransformComponent>();
        tx.Translation = glm::vec3(0.0f);
        tx.SetRotationEuler(glm::vec3(0.0f));
        tx.Scale = glm::vec3(1.0f);
        camera.SetPose(glm::vec3(32.0f, 91.0f, 32.0f), 0.0f, glm::radians(89.0f));

        auto captureForwardEdgeLuma = [&](const glm::vec3& lightDir) -> f64
        {
            light.m_Direction = glm::normalize(lightDir);
            RunEditorFramesOn(*scene, camera, 6u);
            std::vector<u8> pixels;
            u32 w = 0u;
            u32 h = 0u;
            const bool readOk = ReadbackComposite(pixels, w, h);
            EXPECT_TRUE(readOk);
            if (!readOk || w == 0u || h == 0u)
                return 0.0;
            // Integrate luminance across the narrow vertical strip spanning the x = 32 m edge.
            const u32 x0 = (w * 42u) / 100u;
            const u32 x1 = (w * 58u) / 100u;
            const u32 y0 = h / 5u;
            const u32 y1 = h - y0;
            f64 sum = 0.0;
            u64 n = 0;
            for (u32 y = y0; y < y1; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * w + x) * 4u;
                    sum += 0.2126 * pixels[idx + 0u] + 0.7152 * pixels[idx + 1u] + 0.0722 * pixels[idx + 2u];
                    ++n;
                }
            }
            return n > 0 ? sum / static_cast<f64>(n) : 0.0;
        };

        const f64 lumaFromNegX = captureForwardEdgeLuma(glm::vec3(0.85f, -0.52f, 0.0f));
        const f64 lumaFromPosX = captureForwardEdgeLuma(glm::vec3(-0.85f, -0.52f, 0.0f));
        EXPECT_GT(lumaFromNegX, lumaFromPosX + 2.0)
            << "Terrain_PBR Forward +U canopy edge should face -X and brighten when lit from -X";

        scene.Reset();
    }

    TEST_F(ForestContract, FailedCanopyPrepareAfterCancellingWarmRebuildResetsRequestedSource)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("canopy-cancel-warm"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.01f));
        layers[0].SplatmapChannel = 0;

        for (const bool throwException : { false, true })
        {
            SCOPED_TRACE(throwException ? "throwing canopy prepare" : "returning-false canopy prepare");
            auto material = Ref<TerrainMaterial>::Create();
            auto renderer = Ref<FoliageRenderer>::Create();

            RunInFrame([&]()
                       {
                           material->InitializeCPUSplatmaps(16u);
                           auto& splat = material->GetSplatmapData(0u);
                           for (i32 i = 0, count = splat.Num(); i < count; i += 4)
                               splat[i] = 255u;
                           material->UploadSplatmapRegion(0u, 0u, 0u, 16u, 16u);

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true));
                           const u64 published = renderer->GetPublishedRebuildSerial();
                           ASSERT_GT(renderer->GetTotalInstanceCount(), 0u);
                           ASSERT_FALSE(renderer->HasTerrainSourceChanges(*centre, material.get(), dimensions.x,
                                                                          dimensions.y, dimensions.z));

                           material->GetSplatmapData(0u)[0] = 128u;
                           material->UploadSplatmapRegion(0u, 0u, 0u, 1u, 1u);
                           ASSERT_TRUE(renderer->HasTerrainSourceChanges(*centre, material.get(), dimensions.x,
                                                                         dimensions.y, dimensions.z));

                           ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                                dimensions.y, dimensions.z));
                           ASSERT_TRUE(renderer->IsRebuilding());

                           renderer->RefuseNextCanopyUploadForTesting(throwException);
                           renderer->GenerateInstances(layers, *centre, material.get(), dimensions.x, dimensions.y,
                                                       dimensions.z);
                           EXPECT_FALSE(renderer->IsRebuilding());
                           EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
                           EXPECT_TRUE(renderer->HasTerrainSourceChanges(*centre, material.get(), dimensions.x,
                                                                         dimensions.y, dimensions.z)); });
        }
    }

    TEST_F(ForestContract, RefusedLayerThrowsIntoBackoffAndLayerSplatOrClearingSupersedesIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("layer-refuse-backoff"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.01f));
        layers.Add(MakeContractSpecies(0.012f));

        auto material = Ref<TerrainMaterial>::Create();
        auto renderer = Ref<FoliageRenderer>::Create();

        const auto request = [&]()
        {
            return renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x, dimensions.y, dimensions.z);
        };

        RunInFrame([&]()
                   {
                       material->InitializeCPUSplatmaps(16u);
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true)); });
        u64 published = renderer->GetPublishedRebuildSerial();
        const u32 initialCount = renderer->GetTotalInstanceCount();
        ASSERT_GT(initialCount, 0u);

        // 1. Synchronous layer transfer failure triggers 60-frame backoff.
        const std::array cutA{ ForestCorridor{ { 64.0f, 0.0f }, { 64.0f, 128.0f }, 30.0f } };
        ASSERT_TRUE(centre->SetForestClearings(cutA));
        renderer->RefuseForestLayerForTesting(1);
        RunInFrame([&]()
                   {
                       EXPECT_FALSE(request());
                       EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
                       EXPECT_EQ(renderer->GetTotalInstanceCount(), initialCount);
                       EXPECT_TRUE(renderer->HasTerrainSourceChanges(*centre, material.get(), dimensions.x,
                                                                     dimensions.y, dimensions.z));
                       for (i32 frame = 0; frame < 60; ++frame)
                       {
                           EXPECT_FALSE(request()) << "frame " << frame;
                           EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
                       }
                       EXPECT_TRUE(request()); });
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        published = renderer->GetPublishedRebuildSerial();
        const u32 clearedCount = renderer->GetTotalInstanceCount();
        EXPECT_LT(clearedCount, initialCount);

        // 2. Asynchronous layer transfer failure triggers the same catch and 60-frame backoff.
        layers[1].Density = 0.024f;
        renderer->RefuseForestLayerForTesting(1);
        RunInFrame([&]()
                   { ASSERT_TRUE(request()); });
        ASSERT_TRUE(renderer->IsRebuilding());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (renderer->IsRebuilding() && std::chrono::steady_clock::now() < deadline)
        {
            RunInFrame([&]()
                       { renderer->AdvanceRebuild(); });
            std::this_thread::yield();
        }
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer->GetTotalInstanceCount(), clearedCount);
        EXPECT_TRUE(renderer->HasTerrainSourceChanges(*centre, material.get(), dimensions.x, dimensions.y, dimensions.z));

        RunInFrame([&]()
                   {
                       for (i32 frame = 0; frame < 60; ++frame)
                       {
                           EXPECT_FALSE(request()) << "async backoff frame " << frame;
                           EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
                       }
                       EXPECT_TRUE(request()); });
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        published = renderer->GetPublishedRebuildSerial();

        // 3. A layer edit supersedes an active backoff immediately.
        const std::array cutB{ ForestCorridor{ { 64.0f, 0.0f }, { 64.0f, 128.0f }, 20.0f } };
        ASSERT_TRUE(centre->SetForestClearings(cutB));
        renderer->RefuseForestLayerForTesting(1);
        RunInFrame([&]()
                   {
                       EXPECT_FALSE(request());
                       EXPECT_FALSE(request());
                       layers[0].Density = 0.015f;
                       EXPECT_TRUE(request()); });
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        published = renderer->GetPublishedRebuildSerial();

        // 4. A splatmap edit supersedes an active backoff immediately.
        const std::array cutC{ ForestCorridor{ { 64.0f, 0.0f }, { 64.0f, 128.0f }, 24.0f } };
        ASSERT_TRUE(centre->SetForestClearings(cutC));
        renderer->RefuseForestLayerForTesting(1);
        RunInFrame([&]()
                   {
                       EXPECT_FALSE(request());
                       EXPECT_FALSE(request());
                       material->GetSplatmapData(0u)[0] = 64u;
                       material->UploadSplatmapRegion(0u, 0u, 0u, 1u, 1u);
                       EXPECT_TRUE(request()); });
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        published = renderer->GetPublishedRebuildSerial();

        // 5. A clearing edit supersedes an active backoff immediately.
        const std::array cutD{ ForestCorridor{ { 64.0f, 0.0f }, { 64.0f, 128.0f }, 28.0f } };
        ASSERT_TRUE(centre->SetForestClearings(cutD));
        renderer->RefuseForestLayerForTesting(1);
        RunInFrame([&]()
                   {
                       EXPECT_FALSE(request());
                       EXPECT_FALSE(request());
                       ASSERT_TRUE(centre->SetForestClearings({}));
                       EXPECT_TRUE(request()); });
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
    }

    namespace
    {
        class StubReadbackTexture2D final : public Texture2D
        {
          public:
            StubReadbackTexture2D(u32 width, u32 height, bool succeed, u64 returnedBytes, u8 fillAlpha = 0u)
                : m_Spec{ .Width = width, .Height = height, .Format = ImageFormat::RGBA8, .GenerateMips = false },
                  m_Succeed(succeed), m_ReturnedBytes(returnedBytes), m_FillAlpha(fillAlpha)
            {
            }

            const TextureSpecification& GetSpecification() const override
            {
                return m_Spec;
            }
            u32 GetWidth() const override
            {
                return m_Spec.Width;
            }
            u32 GetHeight() const override
            {
                return m_Spec.Height;
            }
            u32 GetRendererID() const override
            {
                return 0u;
            }
            RHI::ResourceHandle GetRHIHandle() const override
            {
                return {};
            }
            std::string_view GetPath() const override
            {
                return {};
            }
            void SetData(void*, u32) override {}
            void Invalidate(std::string_view, u32, u32, const void*, u32) override {}
            void Bind(u32) const override {}
            bool IsLoaded() const override
            {
                return true;
            }
            bool HasAlphaChannel() const override
            {
                return true;
            }
            bool GetData(TArray64<u8>& outData, u32) const override
            {
                if (!m_Succeed)
                    return false;
                outData.Init(0u, static_cast<i64>(m_ReturnedBytes));
                if (m_FillAlpha != 0u)
                {
                    for (i64 offset = 3; offset < outData.Num(); offset += 4)
                        outData[offset] = m_FillAlpha;
                }
                return true;
            }
            AssetType GetAssetType() const override
            {
                return AssetType::Texture2D;
            }
            void SubImage(u32, u32, u32, u32, const void*, u32) override {}
            u32 GetMipLevelCount() const override
            {
                return 1u;
            }
            bool RegenerateMips() override
            {
                return true;
            }
            void SetAlphaCoverageCutoff(f32) override {}
            f32 GetAlphaCoverageCutoff() const override
            {
                return 0.0f;
            }
            void Resize(u32, u32) override {}

          private:
            TextureSpecification m_Spec;
            bool m_Succeed = false;
            u64 m_ReturnedBytes = 0u;
            u8 m_FillAlpha = 0u;
        };

        [[nodiscard]] bool VerifyHorizonTexelCleared(const Ref<Texture2D>& before, const Ref<Texture2D>& after,
                                                     u32 x, u32 y)
        {
            if (!before || !after)
            {
                ADD_FAILURE() << "Horizon canopy texture is null";
                return false;
            }
            if (before == after)
            {
                ADD_FAILURE() << "Horizon canopy texture identity did not change after opening edit";
                return false;
            }
            const auto beforeAlpha = ReadTextureAlpha(before, x, y);
            const auto afterAlpha = ReadTextureAlpha(after, x, y);
            if (!beforeAlpha.has_value() || !afterAlpha.has_value())
                return false;
            if (*beforeAlpha == 0u)
            {
                ADD_FAILURE() << "Horizon canopy texel (" << x << ", " << y
                              << ") had zero alpha before opening edit";
                return false;
            }
            if (*afterAlpha != 0u)
            {
                ADD_FAILURE() << "Horizon canopy texel (" << x << ", " << y
                              << ") still had nonzero alpha (" << static_cast<u32>(*afterAlpha)
                              << ") after opening edit";
                return false;
            }
            return true;
        }

        void PumpRebuildToCompletion(FoliageRenderer& renderer, const std::function<void(const std::function<void()>&)>& runInFrame)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (renderer.IsRebuilding() && std::chrono::steady_clock::now() < deadline)
            {
                runInFrame([&]()
                           { renderer.AdvanceRebuild(); });
                std::this_thread::yield();
            }
        }

        enum class ShadowSurvivorCountStatus : u8
        {
            Ok,
            DispatchFailed,
            ReadbackFailed,
        };

        struct ShadowSurvivorCountResult
        {
            ShadowSurvivorCountStatus Status = ShadowSurvivorCountStatus::DispatchFailed;
            std::optional<u32> Count;
        };

        template<typename DispatchFn, typename ReadbackFn>
        ShadowSurvivorCountResult MeasureShadowSurvivors(DispatchFn&& dispatch, ReadbackFn&& readback)
        {
            if (!dispatch())
            {
                ADD_FAILURE() << "DispatchShadowViewCulling failed";
                return { .Status = ShadowSurvivorCountStatus::DispatchFailed, .Count = std::nullopt };
            }
            FoliageGPUCuller::Readback result{};
            if (!readback(result))
            {
                ADD_FAILURE() << "ReadbackCull failed for shadow view";
                return { .Status = ShadowSurvivorCountStatus::ReadbackFailed, .Count = std::nullopt };
            }
            return { .Status = ShadowSurvivorCountStatus::Ok, .Count = result.PlantsVisible };
        }

        ShadowSurvivorCountResult CountShadowSurvivors(FoliageRenderer& renderer,
                                                       const glm::mat4& shadowVP, const glm::vec3& viewPos,
                                                       const std::function<void(const std::function<void()>&)>& runInFrame)
        {
            const auto shadowInputs = renderer.MakeCullInputs(shadowVP, viewPos);
            return MeasureShadowSurvivors(
                [&]()
                {
                    bool dispatched = false;
                    runInFrame([&]()
                               {
                                   renderer.ResetShadowViewCulling();
                                   dispatched = renderer.DispatchShadowViewCulling(0u, shadowInputs); });
                    return dispatched;
                },
                [&](FoliageGPUCuller::Readback& readback)
                {
                    return renderer.ReadbackCull(FoliageGPUCuller::ViewSlot::Shadow, readback);
                });
        }

        template<typename PendingCountFn, typename ProcessFn>
        bool PumpPendingLoadsToCompletion(PendingCountFn&& pendingCount, ProcessFn&& processCompleted,
                                          std::chrono::steady_clock::duration timeout = std::chrono::seconds(10),
                                          u32* outProcessCalls = nullptr)
        {
            if (outProcessCalls)
                *outProcessCalls = 0u;
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (pendingCount() > 0u)
            {
                processCompleted();
                if (outProcessCalls)
                    ++(*outProcessCalls);
                if (pendingCount() == 0u)
                    return true;
                if (std::chrono::steady_clock::now() >= deadline)
                    return false;
                std::this_thread::yield();
            }
            return true;
        }

        bool PumpStreamerLoadsToCompletion(TerrainStreamer& streamer,
                                           const std::function<void(const std::function<void()>&)>& runInFrame,
                                           std::chrono::steady_clock::duration timeout = std::chrono::seconds(10),
                                           u32* outProcessCalls = nullptr)
        {
            return PumpPendingLoadsToCompletion(
                [&]()
                { return streamer.GetLoadingTileCount(); },
                [&]()
                {
                    runInFrame([&]()
                               { streamer.ProcessCompletedLoads(); });
                },
                timeout, outProcessCalls);
        }
    } // namespace

    TEST_F(ForestContract, ReadTextureAlphaDistinguishesReadbackFailureFromZeroAlpha)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        std::optional<u8> alpha;

        Ref<Texture2D> missing;
        EXPECT_NONFATAL_FAILURE(alpha = ReadTextureAlpha(missing, 0u, 0u), "null texture");
        EXPECT_FALSE(alpha.has_value());

        Ref<Texture2D> failedReadback = Ref<StubReadbackTexture2D>::Create(2u, 2u, false, 0u);
        EXPECT_NONFATAL_FAILURE(alpha = ReadTextureAlpha(failedReadback, 0u, 0u), "GetData failed");
        EXPECT_FALSE(alpha.has_value());

        Ref<Texture2D> shortReadback = Ref<StubReadbackTexture2D>::Create(2u, 2u, true, 4u);
        EXPECT_NONFATAL_FAILURE(alpha = ReadTextureAlpha(shortReadback, 0u, 0u), "Insufficient readback bytes");
        EXPECT_FALSE(alpha.has_value());

        Ref<Texture2D> validZeroAlpha = Ref<StubReadbackTexture2D>::Create(2u, 2u, true, 16u);
        EXPECT_NONFATAL_FAILURE(alpha = ReadTextureAlpha(validZeroAlpha, 2u, 0u), "outside texture dimensions");
        EXPECT_FALSE(alpha.has_value());

        alpha = ReadTextureAlpha(validZeroAlpha, 1u, 1u);
        ASSERT_TRUE(alpha.has_value());
        EXPECT_EQ(*alpha, 0u);
    }

    TEST_F(ForestContract, MeasureShadowSurvivorsReportsDispatchAndReadbackFailuresSeparately)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        bool readbackCalled = false;
        ShadowSurvivorCountResult dispatchFailure;
        EXPECT_NONFATAL_FAILURE(
            dispatchFailure = MeasureShadowSurvivors(
                []()
                { return false; },
                [&](FoliageGPUCuller::Readback&)
                {
                    readbackCalled = true;
                    return true;
                }),
            "DispatchShadowViewCulling failed");
        EXPECT_FALSE(readbackCalled);
        EXPECT_EQ(dispatchFailure.Status, ShadowSurvivorCountStatus::DispatchFailed);
        EXPECT_FALSE(dispatchFailure.Count.has_value());

        ShadowSurvivorCountResult readbackFailure;
        EXPECT_NONFATAL_FAILURE(
            readbackFailure = MeasureShadowSurvivors(
                []()
                { return true; },
                [](FoliageGPUCuller::Readback&)
                { return false; }),
            "ReadbackCull failed");
        EXPECT_EQ(readbackFailure.Status, ShadowSurvivorCountStatus::ReadbackFailed);
        EXPECT_FALSE(readbackFailure.Count.has_value());

        const auto measuredZero = MeasureShadowSurvivors(
            []()
            { return true; },
            [](FoliageGPUCuller::Readback& out)
            {
                out.PlantsVisible = 0u;
                return true;
            });
        EXPECT_EQ(measuredZero.Status, ShadowSurvivorCountStatus::Ok);
        ASSERT_TRUE(measuredZero.Count.has_value());
        EXPECT_EQ(*measuredZero.Count, 0u);

        const auto measuredPositive = MeasureShadowSurvivors(
            []()
            { return true; },
            [](FoliageGPUCuller::Readback& out)
            {
                out.PlantsVisible = 37u;
                return true;
            });
        EXPECT_EQ(measuredPositive.Status, ShadowSurvivorCountStatus::Ok);
        ASSERT_TRUE(measuredPositive.Count.has_value());
        EXPECT_EQ(*measuredPositive.Count, 37u);

        // Real FoliageRenderer paths: dispatch failure on an empty renderer, nothing to read in a
        // slot no view used, and a valid measured zero when the shadow frustum misses the forest.
        const auto runInFrame = [&](const auto& fn)
        { RunInFrame(fn); };
        const glm::mat4 onTerrainShadowVP =
            glm::ortho(-200.0f, 200.0f, -200.0f, 200.0f, -2000.0f, 2000.0f) *
            glm::lookAt(glm::vec3(64.0f, 1500.0f, 64.0f), glm::vec3(64.0f, 750.0f, 64.0f), glm::vec3(0.0f, 0.0f, -1.0f));
        auto emptyRenderer = Ref<FoliageRenderer>::Create();
        ShadowSurvivorCountResult realDispatchFailure;
        EXPECT_NONFATAL_FAILURE(
            realDispatchFailure =
                CountShadowSurvivors(*emptyRenderer, onTerrainShadowVP, glm::vec3(64.0f, 750.0f, 64.0f), runInFrame),
            "DispatchShadowViewCulling failed");
        EXPECT_EQ(realDispatchFailure.Status, ShadowSurvivorCountStatus::DispatchFailed);
        EXPECT_FALSE(realDispatchFailure.Count.has_value());

        auto centre = MakeContractRecipeTerrain(TempDir("shadow-survivor-status"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.04f));
        layers[0].ViewDistance = 120.0f;
        layers[0].FadeStartDistance = 95.0f;
        layers[0].CastShadows = true;

        auto renderer = Ref<FoliageRenderer>::Create();
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });

        // A slot no view culled into has nothing to read.
        FoliageGPUCuller::Readback unused;
        EXPECT_FALSE(renderer->ReadbackCull(static_cast<FoliageGPUCuller::ViewSlot>(FoliageGPUCuller::ShadowSlot(2u)), unused));

        const glm::mat4 offTerrainShadowVP =
            glm::ortho(-50.0f, 50.0f, -50.0f, 50.0f, -200.0f, 200.0f) *
            glm::lookAt(glm::vec3(10000.0f, 1500.0f, 10000.0f), glm::vec3(10000.0f, 750.0f, 10000.0f),
                        glm::vec3(0.0f, 0.0f, -1.0f));
        const auto realZero =
            CountShadowSurvivors(*renderer, offTerrainShadowVP, glm::vec3(10000.0f, 750.0f, 10000.0f), runInFrame);
        EXPECT_EQ(realZero.Status, ShadowSurvivorCountStatus::Ok);
        ASSERT_TRUE(realZero.Count.has_value());
        EXPECT_EQ(*realZero.Count, 0u);
    }

    TEST_F(ForestContract, CasterDistancePublishesWithGenerationAndRetainsOldRangeOnFailure)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("caster-publish"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 80.0f }));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.04f));
        layers[0].ViewDistance = 120.0f;
        layers[0].FadeStartDistance = 95.0f;
        layers[0].CastShadows = true;

        auto renderer = Ref<FoliageRenderer>::Create();
        const auto countShadowSurvivors = [&]() -> ShadowSurvivorCountResult
        {
            const glm::mat4 shadowVP = glm::ortho(-200.0f, 200.0f, -200.0f, 200.0f, -2000.0f, 2000.0f) *
                                       glm::lookAt(glm::vec3(64.0f, 1500.0f, 64.0f), glm::vec3(64.0f, 750.0f, 64.0f),
                                                   glm::vec3(0.0f, 0.0f, -1.0f));
            return CountShadowSurvivors(*renderer, shadowVP, glm::vec3(64.0f, 750.0f, 64.0f),
                                        [&](const auto& fn)
                                        { RunInFrame(fn); });
        };

        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        const u64 published = renderer->GetPublishedRebuildSerial();
        const u64 initialShadowRev = renderer->GetShadowRevision();
        const auto wideCasters = countShadowSurvivors();
        ASSERT_EQ(wideCasters.Status, ShadowSurvivorCountStatus::Ok);
        ASSERT_TRUE(wideCasters.Count.has_value());
        ASSERT_GT(*wideCasters.Count, 0u);

        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 16.0f }));
        renderer->RefuseForestLayerForTesting(0);

        const auto request = [&]()
        {
            return renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y, dimensions.z);
        };

        RunInFrame([&]()
                   {
                       ASSERT_TRUE(request());
                       ASSERT_TRUE(renderer->IsRebuilding()); });
        EXPECT_EQ(renderer->GetShadowRevision(), initialShadowRev);
        {
            const auto duringRebuild = countShadowSurvivors();
            ASSERT_EQ(duringRebuild.Status, ShadowSurvivorCountStatus::Ok);
            ASSERT_TRUE(duringRebuild.Count.has_value());
            EXPECT_EQ(*duringRebuild.Count, *wideCasters.Count);
        }

        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer->GetShadowRevision(), initialShadowRev);
        {
            const auto afterFailure = countShadowSurvivors();
            ASSERT_EQ(afterFailure.Status, ShadowSurvivorCountStatus::Ok);
            ASSERT_TRUE(afterFailure.Count.has_value());
            EXPECT_EQ(*afterFailure.Count, *wideCasters.Count);
        }

        RunInFrame([&]()
                   {
                       for (i32 frame = 0; frame < 60; ++frame)
                           EXPECT_FALSE(request()) << "backoff frame " << frame;
                       ASSERT_TRUE(request()); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        EXPECT_NE(renderer->GetShadowRevision(), initialShadowRev);
        const auto narrowCasters = countShadowSurvivors();
        ASSERT_EQ(narrowCasters.Status, ShadowSurvivorCountStatus::Ok);
        ASSERT_TRUE(narrowCasters.Count.has_value());
        EXPECT_GT(*narrowCasters.Count, 0u);
        EXPECT_LT(*narrowCasters.Count, *wideCasters.Count);
    }

    TEST_F(ForestContract, FailedWarmForestMaskRemovalInvalidatesRequestedSourceForRetry)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("mask-remove-retry"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ForestMask masked{ .Seed = 7, .PatchMetres = 20.0f, .CasterDistance = 68.0f };
        masked.Openings.Add(glm::vec3(64.0f, 64.0f, 48.0f));
        ASSERT_TRUE(centre->SetForestMask(masked));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.03f));

        auto renderer = Ref<FoliageRenderer>::Create();
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        const u64 published = renderer->GetPublishedRebuildSerial();
        const u32 maskedCount = renderer->GetTotalInstanceCount();
        ASSERT_GT(maskedCount, 0u);
        ASSERT_TRUE(renderer->GetCanopy().Find(centre.get()));

        ASSERT_TRUE(centre->SetForestMask(std::nullopt));
        renderer->RefuseForestLayerForTesting(0);
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z)); });
        ASSERT_TRUE(renderer->IsRebuilding());
        EXPECT_FALSE(renderer->HasTerrainSourceChanges(*centre, nullptr, dimensions.x, dimensions.y, dimensions.z));

        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_EQ(renderer->GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer->GetTotalInstanceCount(), maskedCount);
        EXPECT_TRUE(renderer->GetCanopy().Find(centre.get()));
        EXPECT_TRUE(renderer->HasTerrainSourceChanges(*centre, nullptr, dimensions.x, dimensions.y, dimensions.z));

        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z)); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_GT(renderer->GetPublishedRebuildSerial(), published);
        EXPECT_GT(renderer->GetTotalInstanceCount(), maskedCount);
        EXPECT_FALSE(renderer->GetCanopy().Find(centre.get()));
        EXPECT_FALSE(renderer->HasTerrainSourceChanges(*centre, nullptr, dimensions.x, dimensions.y, dimensions.z));
    }

    TEST_F(ForestContract, CanopyOnlyChangesInvalidateTemporalHistoriesWhileIdenticalSubmissionsDoNot)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct RestorePost
        {
            PostProcessSettings Previous = Renderer3D::GetPostProcessSettings();
            ~RestorePost()
            {
                Renderer3D::GetPostProcessSettings() = Previous;
            }
        } restorePost;
        Renderer3D::GetPostProcessSettings().TAAEnabled = true;

        EditorCamera camera(60.0f, 1.0f, 0.5f, 5000.0f);
        camera.SetViewportSize(64u, 64u);
        camera.SetPose({ 64.0f, 800.0f, 64.0f }, 0.0f, glm::radians(45.0f));

        const auto findTaaHistory = []() -> std::optional<Renderer3D::ViewRetainedHistory>
        {
            for (const auto& history : Renderer3D::GetViewRetainedState(kMainRenderView).Histories)
            {
                if (history.Key.Effect == TemporalHistoryEffect::TAA &&
                    history.Key.Plane == TemporalHistoryPlane::Signal)
                {
                    return history;
                }
            }
            return std::nullopt;
        };
        const auto warmTaa = [&]()
        {
            RunEditorFrames(camera, 4u);
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            ASSERT_TRUE(history->Valid);
            ASSERT_GE(history->Age, 3u);
        };

        auto centre = MakeContractRecipeTerrain(TempDir("canopy-temporal-history"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        const ForestMask uniformMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f };
        ASSERT_TRUE(centre->SetForestMask(uniformMask));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.02f));

        auto renderer = Ref<FoliageRenderer>::Create();
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        const u64 initialGeneration = renderer->GetInstanceRegistry().GetGeneration();
        ASSERT_GT(renderer->GetTotalInstanceCount(), 0u);
        ASSERT_TRUE(renderer->GetCanopy().Find(centre.get()));

        // 1. Identical warm forest submission preserves temporal history.
        ASSERT_NO_FATAL_FAILURE(warmTaa());
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z)); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_TRUE(history->Valid);
        }

        // 2. Warm SetForestMask(std::nullopt) with PatchMetres=0 keeps identical roots/generation
        //    while removing canopy and invalidating temporal history.
        ASSERT_NO_FATAL_FAILURE(warmTaa());
        ASSERT_TRUE(centre->SetForestMask(std::nullopt));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z)); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_EQ(renderer->GetInstanceRegistry().GetGeneration(), initialGeneration);
        EXPECT_FALSE(renderer->GetCanopy().Find(centre.get()));
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_FALSE(history->Valid);
        }

        // 3. Synchronous SetForestMask(std::nullopt) (RequestRebuild(..., true)) also invalidates
        //    temporal history, while an identical synchronous submission preserves it.
        ASSERT_TRUE(centre->SetForestMask(uniformMask));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        ASSERT_TRUE(renderer->GetCanopy().Find(centre.get()));
        ASSERT_NO_FATAL_FAILURE(warmTaa());
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_TRUE(history->Valid);
        }

        ASSERT_TRUE(centre->SetForestMask(std::nullopt));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        EXPECT_EQ(renderer->GetInstanceRegistry().GetGeneration(), initialGeneration);
        EXPECT_FALSE(renderer->GetCanopy().Find(centre.get()));
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_FALSE(history->Valid);
        }

        // 4. ClearInstances with zero centre roots and active canopy invalidates once, and a repeat
        //    ClearInstances on an already-empty renderer is a no-op.
        auto barrenCentre = MakeContractRecipeTerrain(TempDir("canopy-barren-clear"), 245u);
        ASSERT_TRUE(barrenCentre && barrenCentre->GetRecipe() && barrenCentre->GetRecipe()->Forest);
        auto barrenRenderer = Ref<FoliageRenderer>::Create();
        RunInFrame([&]()
                   { ASSERT_TRUE(barrenRenderer->RequestRebuild(layers, *barrenCentre, nullptr, dimensions.x,
                                                                dimensions.y, dimensions.z, nullptr, true)); });
        ASSERT_EQ(barrenRenderer->GetTotalInstanceCount(), 0u);
        ASSERT_GT(barrenRenderer->GetCanopy().GetCachedMapCount(), 0u);

        ASSERT_NO_FATAL_FAILURE(warmTaa());
        RunInFrame([&]()
                   { barrenRenderer->ClearInstances(); });
        EXPECT_EQ(barrenRenderer->GetCanopy().GetCachedMapCount(), 0u);
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_FALSE(history->Valid);
        }

        ASSERT_NO_FATAL_FAILURE(warmTaa());
        RunInFrame([&]()
                   { barrenRenderer->ClearInstances(); });
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_TRUE(history->Valid);
        }

        // 5. Horizon-only ForestMask change (opening outside centre, zero root delta) invalidates
        //    temporal history, while an identical repeat with the same streamer preserves it.
        TerrainStreamerConfig streamerConfig;
        streamerConfig.TileWorldSize = 128.0f;
        streamerConfig.HeightScale = 1500.0f;
        streamerConfig.TileResolution = 65u;
        streamerConfig.LoadRadius = 1u;
        streamerConfig.MaxLoadedTiles = 9u;
        streamerConfig.TileDirectory = FString(TempDir("canopy-horizon-history").string());
        auto streamer = Ref<TerrainStreamer>::Create();
        streamer->Initialize(streamerConfig);
        RunInFrame([&]()
                   { streamer->Update(glm::vec3(64.0f, 0.0f, 64.0f), 1u); });
        ASSERT_TRUE(PumpStreamerLoadsToCompletion(*streamer, [&](const auto& fn)
                                                  { RunInFrame(fn); }))
            << "TerrainStreamer still had " << streamer->GetLoadingTileCount() << " pending tile loads after deadline";
        TArray<Ref<TerrainTile>> readyTiles;
        streamer->GetReadyTiles(readyTiles);
        ASSERT_FALSE(readyTiles.IsEmpty());

        // One point asked for on its own is the point a gathered sampler answers, on every tile.
        {
            auto streamed = Scene::Create();
            auto& ground = streamed->CreateEntity("Streamed ground").AddComponent<TerrainComponent>();
            ground.m_StreamingEnabled = true;
            ground.m_Streamer = streamer;
            const TerrainGroundSampler gathered(*streamed);
            ASSERT_FALSE(gathered.IsEmpty());
            u32 answered = 0;
            for (f32 z = -180.0f; z <= 310.0f; z += 35.0f)
            {
                for (f32 x = -180.0f; x <= 310.0f; x += 35.0f)
                {
                    const auto once = SampleTerrainGroundHeight(*streamed, x, z), known = gathered.HeightAt(x, z);
                    ASSERT_EQ(once.has_value(), known.has_value()) << x << ", " << z;
                    if (known)
                        EXPECT_FLOAT_EQ(*once, *known) << x << ", " << z;
                    answered += known.has_value();
                }
            }
            EXPECT_GT(answered, 50u);
            EXPECT_FALSE(SampleTerrainGroundHeight(*streamed, -180.0f, 0.0f)) << "control: past the loaded tiles";
        }

        ASSERT_TRUE(centre->SetForestMask(uniformMask));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, streamer.get(), true)); });
        const u64 generationWithStreamer = renderer->GetInstanceRegistry().GetGeneration();
        const auto horizonTile = streamer->GetTile(-1, 0);
        ASSERT_TRUE(horizonTile && horizonTile->GetTerrainData());
        const auto horizonBefore = renderer->GetCanopy().Find(horizonTile->GetTerrainData().get());
        ASSERT_TRUE(horizonBefore);

        ASSERT_NO_FATAL_FAILURE(warmTaa());
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, streamer.get())); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_TRUE(history->Valid);
        }

        ForestMask horizonOpening = uniformMask;
        horizonOpening.Openings.Add(glm::vec3(-64.0f, 64.0f, 32.0f));
        ASSERT_TRUE(centre->SetForestMask(horizonOpening));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, streamer.get())); });
        PumpRebuildToCompletion(*renderer, [&](const auto& fn)
                                { RunInFrame(fn); });
        ASSERT_FALSE(renderer->IsRebuilding());
        EXPECT_EQ(renderer->GetInstanceRegistry().GetGeneration(), generationWithStreamer);
        const auto horizonAfter = renderer->GetCanopy().Find(horizonTile->GetTerrainData().get());
        ASSERT_TRUE(horizonAfter);
        RunInFrame([&]()
                   {
                       const auto crown = CrownNearMiddle(horizonBefore);
                       ASSERT_TRUE(crown.has_value());
                       EXPECT_TRUE(VerifyHorizonTexelCleared(horizonBefore, horizonAfter, crown->x, crown->y)); });
        {
            const auto history = findTaaHistory();
            ASSERT_TRUE(history.has_value());
            EXPECT_FALSE(history->Valid);
        }
    }

    TEST_F(ForestContract, PumpStreamerLoadsToCompletionProcessesInsideLoopAndEnforcesDeadline)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // 1. A finished load is only removed by ProcessCompletedLoads(); the loop must call it on
        //    each poll and return immediately once pending loads drop to zero.
        u32 pending = 1u;
        u32 processCalls = 0u;
        const bool syntheticDrained = PumpPendingLoadsToCompletion(
            [&]()
            { return pending; },
            [&]()
            {
                pending = 0u;
            },
            std::chrono::seconds(2),
            &processCalls);
        EXPECT_TRUE(syntheticDrained);
        EXPECT_EQ(processCalls, 1u);

        // 2. If loads remain pending when the deadline expires, the helper reports failure.
        u32 stuckProcessCalls = 0u;
        const bool stuckDrained = PumpPendingLoadsToCompletion(
            []()
            { return 1u; },
            []() {},
            std::chrono::milliseconds(20),
            &stuckProcessCalls);
        EXPECT_FALSE(stuckDrained);
        EXPECT_GE(stuckProcessCalls, 1u);

        // 3. Real TerrainStreamer tiles queued by InitializeHorizon (which does not call
        //    ProcessCompletedLoads) must be drained by PumpStreamerLoadsToCompletion.
        auto horizonCentre = MakeContractHorizonRecipeTerrain(TempDir("streamer-pump-contract"));
        ASSERT_TRUE(horizonCentre && horizonCentre->GetRecipe() && horizonCentre->GetRecipe()->Radius == 1);
        auto streamer = Ref<TerrainStreamer>::Create();
        streamer->InitializeHorizon(horizonCentre, { 128.0f, 128.0f }, 1500.0f);
        ASSERT_EQ(streamer->GetLoadingTileCount(), 8u);
        ASSERT_EQ(streamer->GetLoadedTileCount(), 0u);

        u32 realProcessCalls = 0u;
        const bool realDrained = PumpStreamerLoadsToCompletion(
            *streamer,
            [&](const auto& fn)
            { RunInFrame(fn); },
            std::chrono::seconds(10),
            &realProcessCalls);
        EXPECT_TRUE(realDrained);
        EXPECT_GE(realProcessCalls, 1u);
        EXPECT_EQ(streamer->GetLoadingTileCount(), 0u);
        TArray<Ref<TerrainTile>> readyTiles;
        streamer->GetReadyTiles(readyTiles);
        EXPECT_EQ(readyTiles.Num(), 8);
    }

    TEST_F(ForestContract, UndoVerificationDetectsMovedTreesAndUnrestoredCanopy)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto centre = MakeContractRecipeTerrain(TempDir("undo-verification-contract"));
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        ASSERT_TRUE(centre->SetForestMask(ForestMask{ .Seed = 7, .PatchMetres = 0.0f, .CasterDistance = 68.0f }));

        constexpr glm::vec3 dimensions{ 128.0f, 128.0f, 1500.0f };
        TArray<FoliageLayer> layers;
        layers.Add(MakeContractSpecies(0.03f));

        auto renderer = Ref<FoliageRenderer>::Create();
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });

        const std::array cuts{ ForestCorridor{ { 64.0f, 16.0f }, { 64.0f, 112.0f }, 30.0f } };
        const auto savedInstances = SnapshotForestInstances(renderer->GetInstanceRegistry().GetRecords(), cuts);
        ASSERT_FALSE(savedInstances.empty());
        const bool hasInsideCut = std::ranges::any_of(savedInstances, [](const SavedForestInstance& item)
                                                      { return item.InsideCut; });
        const bool hasOutsideCut = std::ranges::any_of(savedInstances, [](const SavedForestInstance& item)
                                                       { return !item.InsideCut; });
        ASSERT_TRUE(hasInsideCut);
        ASSERT_TRUE(hasOutsideCut);

        const auto beforeCanopy = renderer->GetCanopy().Find(centre.get());
        ASSERT_TRUE(beforeCanopy);

        ASSERT_TRUE(centre->SetForestClearings(cuts));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        ASSERT_LT(renderer->GetTotalInstanceCount(), static_cast<u32>(savedInstances.size()));
        const auto clearedCanopy = renderer->GetCanopy().Find(centre.get());
        ASSERT_TRUE(clearedCanopy);

        ASSERT_TRUE(centre->SetForestClearings({}));
        RunInFrame([&]()
                   { ASSERT_TRUE(renderer->RequestRebuild(layers, *centre, nullptr, dimensions.x, dimensions.y,
                                                          dimensions.z, nullptr, true)); });
        const auto restoredCanopy = renderer->GetCanopy().Find(centre.get());
        ASSERT_TRUE(restoredCanopy);

        bool ranNegativeControls = false;
        ASSERT_NO_FATAL_FAILURE(RunForestUndoInstanceVerificationAndNegativeControls(
            savedInstances, renderer->GetInstanceRegistry().GetRecords(), cuts, &ranNegativeControls));
        EXPECT_TRUE(ranNegativeControls);
        RunInFrame([&]()
                   { EXPECT_TRUE(VerifyCanopyCorridorRestored(beforeCanopy, clearedCanopy, restoredCanopy,
                                                              { dimensions.x, dimensions.y }, cuts)); });

        const auto staleClearedCopy = Ref<StubReadbackTexture2D>::Create(8u, 8u, true, 256u, 0u);
        const auto stubBefore = Ref<StubReadbackTexture2D>::Create(8u, 8u, true, 256u, 200u);
        const auto stubCleared = Ref<StubReadbackTexture2D>::Create(8u, 8u, true, 256u, 0u);
        bool verified = true;
        EXPECT_NONFATAL_FAILURE(
            verified = VerifyCanopyCorridorRestored(stubBefore, stubCleared, staleClearedCopy,
                                                    { dimensions.x, dimensions.y }, cuts),
            "corridor texel");
        EXPECT_FALSE(verified);

        // Fatal positive-check contract: if undo returns no records, verification stops fatally
        // with the original count-mismatch diagnostic before executing negative controls.
        bool ranNegativeControlsOnEmpty = false;
        ::testing::TestPartResultArray emptyUndoResults;
        {
            ::testing::ScopedFakeTestPartResultReporter reporter(
                ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &emptyUndoResults);
            TArray<FoliageInstanceRecord> emptyRecords;
            RunForestUndoInstanceVerificationAndNegativeControls(
                savedInstances, emptyRecords, cuts, &ranNegativeControlsOnEmpty);
        }
        EXPECT_FALSE(ranNegativeControlsOnEmpty);
        bool sawFatalFailure = false;
        bool sawCountMismatch = false;
        for (int i = 0; i < emptyUndoResults.size(); ++i)
        {
            const auto& part = emptyUndoResults.GetTestPartResult(i);
            sawFatalFailure |= part.fatally_failed();
            if (part.message() && std::string_view(part.message()).find("Restored instance count mismatch") != std::string_view::npos)
                sawCountMismatch = true;
        }
        EXPECT_TRUE(sawFatalFailure);
        EXPECT_TRUE(sawCountMismatch);
    }

    TEST_F(ForestContract, VerifyCutFrameCullViewsRequiresExpectedCsmSlotsAndAllowsZeroSurvivors)
    {
        constexpr u32 kExpectedShadows = ShadowMap::MAX_CSM_CASCADES;
        const auto capacityFn = [](u32)
        { return 100u; };
        const auto readFive = [](FoliageGPUCuller::ViewSlot, FoliageGPUCuller::Readback& view)
        {
            view = { .PlantsVisible = 5u, .Wanted = 6u };
            return true;
        };

        // All expected slots active, with zero survivors on shadow cascades: must pass cleanly.
        const auto zeroSurvivorResult = VerifyCutFrameCullViews(
            kExpectedShadows,
            [](u32)
            { return true; },
            [](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
            {
                view = {};
                if (slot == FoliageGPUCuller::ViewSlot::Main)
                    view = { .PlantsVisible = 20u, .Wanted = 22u };
                return true;
            },
            capacityFn);
        EXPECT_TRUE(zeroSurvivorResult.AllExpectedSlotsActive);
        EXPECT_TRUE(zeroSurvivorResult.ReadbackSucceeded);
        EXPECT_FALSE(zeroSurvivorResult.Dropped);
        EXPECT_EQ(zeroSurvivorResult.MainSubmitted, 20u);
        EXPECT_EQ(zeroSurvivorResult.ShadowSubmitted, 0u);

        // Missing expected CSM cascade slot 2: must fail even when other cascades succeed.
        FrameCullCheckResult missingCascadeResult;
        EXPECT_NONFATAL_FAILURE(
            missingCascadeResult = VerifyCutFrameCullViews(
                kExpectedShadows,
                [](u32 slot)
                { return slot != FoliageGPUCuller::ShadowSlot(1u); },
                readFive, capacityFn),
            "expected CSM shadow cull slot 2 absent");
        EXPECT_FALSE(missingCascadeResult.AllExpectedSlotsActive);

        // Missing main slot 0: must fail.
        FrameCullCheckResult missingMainResult;
        EXPECT_NONFATAL_FAILURE(
            missingMainResult = VerifyCutFrameCullViews(
                kExpectedShadows,
                [](u32 slot)
                { return slot != static_cast<u32>(FoliageGPUCuller::ViewSlot::Main); },
                readFive, capacityFn),
            "main cull absent");
        EXPECT_FALSE(missingMainResult.AllExpectedSlotsActive);

        // Active cascade with overflow demand: must report Dropped.
        const auto overflowResult = VerifyCutFrameCullViews(
            kExpectedShadows,
            [](u32)
            { return true; },
            [&](FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& view)
            {
                (void)readFive(slot, view);
                if (static_cast<u32>(slot) == FoliageGPUCuller::ShadowSlot(2u))
                    view.Demand = 12u;
                return true;
            },
            capacityFn);
        EXPECT_TRUE(overflowResult.AllExpectedSlotsActive);
        EXPECT_TRUE(overflowResult.ReadbackSucceeded);
        EXPECT_TRUE(overflowResult.Dropped);
    }

    TEST_F(ForestContract, VerifyTileCanopiesRetainedCatchesNonFirstTileEvictionOrReplacement)
    {
        auto terrain0 = Ref<TerrainData>::Create();
        auto terrain1 = Ref<TerrainData>::Create();
        auto terrain2 = Ref<TerrainData>::Create();
        const auto tex0 = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);
        const auto tex1 = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);
        const auto tex2 = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);
        const auto replacedTex1 = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);

        const std::vector<SavedTileCanopy> snapshot{
            { .GridX = -1, .GridZ = 0, .Terrain = terrain0, .Canopy = tex0 },
            { .GridX = 1, .GridZ = 0, .Terrain = terrain1, .Canopy = tex1 },
            { .GridX = 0, .GridZ = 1, .Terrain = terrain2, .Canopy = tex2 },
        };

        // All tiles retained: passes.
        EXPECT_TRUE(VerifyTileCanopiesRetainedWithLookup(snapshot, [&](const TerrainData* t) -> Ref<Texture2D>
                                                         {
            if (t == terrain0.get())
                return tex0;
            if (t == terrain1.get())
                return tex1;
            if (t == terrain2.get())
                return tex2;
            return nullptr; }));

        // Non-first tile evicted while tiles[0] stays intact: must fail.
        bool retained = true;
        EXPECT_NONFATAL_FAILURE(
            retained = VerifyTileCanopiesRetainedWithLookup(snapshot, [&](const TerrainData* t) -> Ref<Texture2D>
                                                            {
                if (t == terrain0.get())
                    return tex0;
                if (t == terrain1.get())
                    return tex1;
                return nullptr; }),
            "evicted");
        EXPECT_FALSE(retained);

        // Non-first tile replaced with a new texture while tiles[0] stays intact: must fail.
        retained = true;
        EXPECT_NONFATAL_FAILURE(
            retained = VerifyTileCanopiesRetainedWithLookup(snapshot, [&](const TerrainData* t) -> Ref<Texture2D>
                                                            {
                if (t == terrain0.get())
                    return tex0;
                if (t == terrain1.get())
                    return replacedTex1;
                if (t == terrain2.get())
                    return tex2;
                return nullptr; }),
            "replaced");
        EXPECT_FALSE(retained);
    }

    TEST_F(ForestContract, VerifyHorizonTexelClearedRejectsUnchangedReupload)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto forestedBefore = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);
        const auto unchangedReupload = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 200u);
        const auto emptyBefore = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 0u);
        const auto clearedAfter = Ref<StubReadbackTexture2D>::Create(4u, 4u, true, 64u, 0u);

        bool verified = true;
        EXPECT_NONFATAL_FAILURE(verified = VerifyHorizonTexelCleared(forestedBefore, unchangedReupload, 2u, 2u),
                                "still had nonzero alpha");
        EXPECT_FALSE(verified);

        verified = true;
        EXPECT_NONFATAL_FAILURE(verified = VerifyHorizonTexelCleared(emptyBefore, clearedAfter, 2u, 2u),
                                "zero alpha before");
        EXPECT_FALSE(verified);

        EXPECT_TRUE(VerifyHorizonTexelCleared(forestedBefore, clearedAfter, 2u, 2u));
    }

    TEST_F(ForestContract, ImmediateNonForestRebuildIncludesSnapshotWorkInTimings)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto terrain = Ref<TerrainData>::Create();
        terrain->CreateFlat(17u, 0.5f);
        ASSERT_FALSE(terrain->GetRecipe().has_value());

        constexpr u32 kSplatRes = 1024u;
        constexpr glm::vec3 dimensions{ 16.0f, 16.0f, 20.0f };
        TArray<FoliageLayer> layers;
        FoliageLayer grass;
        grass.Name = "Grass";
        grass.Enabled = true;
        grass.Density = 0.1f;
        grass.MinSlopeAngle = 0.0f;
        grass.MaxSlopeAngle = 90.0f;
        grass.SplatmapChannel = 0;
        grass.ExclusionSplatmapChannel = 1;
        grass.ExclusionThreshold = 0.5f;
        layers.Add(grass);

        TArray<u8> exclusionWeights;
        exclusionWeights.SetNumZeroed(static_cast<i32>(kSplatRes * kSplatRes));
        for (i32 i = 0; i < exclusionWeights.Num() / 2; ++i)
            exclusionWeights[i] = 255u;

        auto material = Ref<TerrainMaterial>::Create();
        auto renderer = Ref<FoliageRenderer>::Create();

        RunInFrame([&]()
                   {
                       material->AddLayer(TerrainLayer{});
                       material->InitializeCPUSplatmaps(kSplatRes);
                       // Warm once so one-time quad VAO/VBO creation does not mask missing snapshot time.
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *terrain, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       const u32 initialCount = renderer->GetTotalInstanceCount();
                       ASSERT_GT(initialCount, 0u);

                       // Measure pure CPU snapshot + exclusion floor (no GPU readback) across 3 warm runs.
                       f64 minCpuSnapshotMs = std::numeric_limits<f64>::max();
                       for (int trial = 0; trial < 3; ++trial)
                       {
                           const auto t0 = std::chrono::steady_clock::now();
                           auto snapshot = FoliagePlacement::SnapshotMasks(material.get(), terrain.get());
                           FoliagePlacement::ApplyExclusion(snapshot, 1u, exclusionWeights);
                           const f64 elapsedMs = std::chrono::duration<f64, std::milli>(
                                                     std::chrono::steady_clock::now() - t0)
                                                     .count();
                           EXPECT_EQ(snapshot.Resolution, kSplatRes);
                           ASSERT_EQ(snapshot.Construction.Num(), exclusionWeights.Num());
                           EXPECT_EQ(snapshot.Construction[0], 255u);
                           minCpuSnapshotMs = std::min(minCpuSnapshotMs, elapsedMs);
                       }
                       ASSERT_GT(minCpuSnapshotMs, 0.0);

                       // Mark GPU splatmaps stale so RequestRebuild pays GPU readback + splatmap copy + exclusion.
                       material->MarkSplatmapsGPUModified();
                       renderer->SetExclusion(1u, exclusionWeights);
                       ASSERT_TRUE(renderer->RequestRebuild(layers, *terrain, material.get(), dimensions.x,
                                                            dimensions.y, dimensions.z, nullptr, true));
                       EXPECT_FALSE(renderer->IsRebuilding());
                       EXPECT_GT(renderer->GetTotalInstanceCount(), 0u);
                       EXPECT_LT(renderer->GetTotalInstanceCount(), initialCount);

                       const auto& timings = renderer->GetRebuildTimings();
                       const f64 latencyMs = renderer->GetRebuildLatencyMs();
                       const f64 minExpectedSnapshotMs = minCpuSnapshotMs * 0.25;
                       EXPECT_GT(timings.TerrainSnapshotMs, minExpectedSnapshotMs);
                       EXPECT_GE(timings.TotalMs, timings.TerrainSnapshotMs);
                       EXPECT_GE(latencyMs, timings.TerrainSnapshotMs);
                       EXPECT_GE(latencyMs, timings.TotalMs);
                       EXPECT_GT(timings.TotalMs, minExpectedSnapshotMs);
                       EXPECT_GT(latencyMs, minExpectedSnapshotMs); });
    }
} // namespace OloEngine::Tests
