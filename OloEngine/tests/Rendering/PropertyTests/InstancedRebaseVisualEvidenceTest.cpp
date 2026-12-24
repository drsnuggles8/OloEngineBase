// OLO_TEST_LAYER: L8
// =============================================================================
// InstancedRebaseVisualEvidenceTest.cpp — inline and asset-backed
// InstancedMeshComponent batches stay put and carry no shift-sized velocity
// across Scene::RebaseOrigin on every rendering path and backend (issue #2039).
//
// Scene layout (centred at kFarCenter = (50 km, 0, -40 km)):
//   * Left field  (inline batch, 64 cubes, red/green split) — CPU-culled route.
//   * Right field (shared InstancePlacementAsset, 1156 cubes, blue/yellow
//     split) — GPU-culled route.
//   * Primary CameraComponent looking straight at both fields.
//
// Contract pinned across {OpenGL, Vulkan} x {Forward, Forward+, Deferred}:
//   1. Before and after Scene::RebaseOrigin(-kFarCenter), both fields render at
//      the same screen positions with near-identical pixels (RMSE < 5.0).
//   2. On the very first frame after RebaseOrigin, the GPU velocity target
//      shows no shift-sized motion spike (peak |velocity| < 1e-3).
//   3. The shared InstancePlacementAsset stays unshifted world-space data.
//
// Evidence: OloEditor/assets/tests/visual/InstancedRebase_<Backend>_<Path>_Before.png
// and ..._After.png. Runs in the --olo-rhi=vulkan process too.
// =============================================================================

#include "OloEnginePCH.h"

#include "ProjectIsolation.h"
#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetTypes.h"
#include "OloEngine/Asset/InstancePlacementAsset.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 256;
        constexpr f32 kCaptureTime = 4.0f;
        constexpr f32 kCameraDistance = 8.0f;
        constexpr f32 kFieldSpan = 3.6f;
        constexpr i32 kInlineGrid = 8; // 64 instances: CPU-culled route
        constexpr i32 kAssetGrid = 34; // 1156 instances: GPU-culled route
        constexpr glm::vec3 kFarCenter{ 50000.0f, 0.0f, -40000.0f };
        constexpr u32 kForwardVelocityAttachment = 3u;

        const glm::vec4 kRed(1.0f, 0.05f, 0.05f, 1.0f);
        const glm::vec4 kGreen(0.05f, 1.0f, 0.05f, 1.0f);
        const glm::vec4 kBlue(0.05f, 0.05f, 1.0f, 1.0f);
        const glm::vec4 kYellow(1.0f, 1.0f, 0.05f, 1.0f);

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

        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(rgba.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(rgba.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "failed to write " << file;
        }

        [[nodiscard]] f64 Rgba8Rmse(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            if (a.size() != b.size() || a.empty())
                return std::numeric_limits<f64>::max();
            f64 sumSq = 0.0;
            sizet count = 0;
            for (sizet i = 0; i + 3 < a.size(); i += 4)
            {
                for (int c = 0; c < 3; ++c)
                {
                    const f64 d = static_cast<f64>(a[i + c]) - static_cast<f64>(b[i + c]);
                    sumSq += d * d;
                    ++count;
                }
            }
            return count ? std::sqrt(sumSq / static_cast<f64>(count)) : 0.0;
        }

        [[nodiscard]] glm::vec3 MeanRgb(const std::vector<u8>& rgba, u32 cx, u32 cy, u32 halfExtent)
        {
            const u32 x0 = cx > halfExtent ? cx - halfExtent : 0u;
            const u32 y0 = cy > halfExtent ? cy - halfExtent : 0u;
            const u32 x1 = std::min(kSize - 1u, cx + halfExtent);
            const u32 y1 = std::min(kSize - 1u, cy + halfExtent);
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (u32 y = y0; y <= y1; ++y)
            {
                for (u32 x = x0; x <= x1; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * kSize + x) * 4u;
                    sum.r += static_cast<f64>(rgba[idx + 0]);
                    sum.g += static_cast<f64>(rgba[idx + 1]);
                    sum.b += static_cast<f64>(rgba[idx + 2]);
                    ++count;
                }
            }
            return count ? glm::vec3(sum / static_cast<f64>(count)) : glm::vec3(0.0f);
        }

        [[nodiscard]] std::vector<InstanceData> BuildWallInstances(const glm::vec3& centre, i32 gridDim,
                                                                   const glm::vec4& leftColor,
                                                                   const glm::vec4& rightColor)
        {
            std::vector<InstanceData> out;
            out.reserve(static_cast<sizet>(gridDim) * static_cast<sizet>(gridDim));
            const f32 pitch = kFieldSpan / static_cast<f32>(gridDim);
            for (i32 gy = 0; gy < gridDim; ++gy)
            {
                for (i32 gx = 0; gx < gridDim; ++gx)
                {
                    const f32 x = centre.x + (static_cast<f32>(gx) + 0.5f) * pitch - 0.5f * kFieldSpan;
                    const f32 y = centre.y + (static_cast<f32>(gy) + 0.5f) * pitch - 0.5f * kFieldSpan;
                    InstanceData inst;
                    inst.Transform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(x, y, centre.z)),
                                                glm::vec3(pitch));
                    inst.Normal = glm::transpose(glm::inverse(inst.Transform));
                    inst.PrevTransform = inst.Transform;
                    inst.Color = (gx < gridDim / 2) ? leftColor : rightColor;
                    out.push_back(inst);
                }
            }
            return out;
        }

        struct ScopedMockTime
        {
            explicit ScopedMockTime(f32 t)
                : m_HadMock(Time::HasMockTime()), m_Previous(Time::GetMockTime())
            {
                Time::SetMockTime(t);
            }
            ~ScopedMockTime()
            {
                if (m_HadMock)
                    Time::SetMockTime(m_Previous);
                else
                    Time::ClearMockTime();
            }
            ScopedMockTime(const ScopedMockTime&) = delete;
            ScopedMockTime& operator=(const ScopedMockTime&) = delete;

          private:
            bool m_HadMock;
            f32 m_Previous;
        };
    } // namespace

    class InstancedRebaseFixtureBase : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        [[nodiscard]] virtual RenderingPath TargetRenderingPath() const
        {
            return RenderingPath::Forward;
        }

        void BuildScene() override
        {
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                m_ProjectGuard.emplace();
                ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
                    OloEngine::Tests::TempDir("project"), "InstancedRebaseEvidence"))
                    << "failed to mount temp project for InstancedRebaseEvidence";
            }

            EnableRendering(kSize, kSize);

            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = TargetRenderingPath();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            pp.TAAEnabled = false;
            Renderer3D::ApplyRendererSettings();
            Renderer3D::SetCameraRelativeEnabled(true);

            Entity camera = GetScene().CreateEntity("Camera");
            camera.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(0.0f, 0.0f, kCameraDistance);
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(60.0f), 0.05f, 100.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Direction = glm::normalize(glm::vec3(0.15f, -0.2f, -1.0f));
            dl.m_Color = glm::vec3(1.0f);
            dl.m_Intensity = 1.0f;

            Ref<MeshSource> cubeSource;
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                cubeSource = cube->GetMeshSource();
            ASSERT_TRUE(cubeSource);

            const f32 halfWidth = kCameraDistance * std::tan(glm::radians(30.0f));

            // Left field: inline batch (CPU-culled route).
            m_InlineEntity = GetScene().CreateEntity("InlineWall");
            auto& inlineImc = m_InlineEntity.AddComponent<InstancedMeshComponent>();
            inlineImc.MeshSource = cubeSource;
            inlineImc.CastShadows = false;
            const auto inlinePlacements =
                BuildWallInstances(kFarCenter + glm::vec3(-0.5f * halfWidth, 0.0f, 0.0f), kInlineGrid, kRed, kGreen);
            inlineImc.Instances.Reserve(static_cast<i32>(inlinePlacements.size()));
            for (const auto& inst : inlinePlacements)
                inlineImc.Instances.Add(inst);

            // Right field: shared InstancePlacementAsset (GPU-culled route).
            // Snapshot existing memory-only assets before registration so
            // TearDown removes what this fixture added when reusing an active
            // project/asset manager.
            m_MemoryAssetGuard.emplace();
            auto assetPlacements =
                BuildWallInstances(kFarCenter + glm::vec3(0.5f * halfWidth, 0.0f, 0.0f), kAssetGrid, kBlue, kYellow);
            m_PlacementAsset = Ref<InstancePlacementAsset>::Create(std::move(assetPlacements));
            const AssetHandle placementHandle =
                AssetManager::AddMemoryOnlyAsset<InstancePlacementAsset>(m_PlacementAsset);
            ASSERT_NE(static_cast<u64>(placementHandle), 0u);

            m_AssetEntity = GetScene().CreateEntity("AssetWall");
            auto& assetImc = m_AssetEntity.AddComponent<InstancedMeshComponent>();
            assetImc.MeshSource = cubeSource;
            assetImc.CastShadows = false;
            assetImc.PlacementAssetHandle = placementHandle;
        }

        void TearDown() override
        {
            RendererAttachedTest::TearDown();
            m_PlacementAsset.Reset();
            m_MemoryAssetGuard.reset();
            m_ProjectGuard.reset();
        }

        void ReadVelocityPeak(f32& outPeak)
        {
            outPeak = -1.0f;
            RHI::ResourceHandle velocityHandle{};
            u32 w = 0;
            u32 h = 0;
            if (TargetRenderingPath() == RenderingPath::Deferred)
            {
                auto* pass = static_cast<SceneRenderPass*>(
                    Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                ASSERT_TRUE(pass && pass->GetGBuffer()) << "Deferred GBuffer unavailable";
                const auto& gb = pass->GetGBuffer();
                velocityHandle = gb->GetColorAttachmentHandle(GBuffer::Velocity);
                w = gb->GetWidth();
                h = gb->GetHeight();
            }
            else
            {
                auto sceneFB = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(sceneFB) << "Forward/Forward+ SceneColor framebuffer unavailable";
                velocityHandle = sceneFB->GetColorAttachmentHandle(kForwardVelocityAttachment);
                w = sceneFB->GetSpecification().Width;
                h = sceneFB->GetSpecification().Height;
            }
            ASSERT_TRUE(velocityHandle.IsValid()) << "velocity attachment handle is invalid";
            std::vector<f32> velocity;
            ReadbackRgbaFloat(velocityHandle, w, h, velocity);
            ASSERT_EQ(velocity.size(), static_cast<sizet>(w) * h * 4u);

            // Inspect only the interior bands where the two instanced walls
            // sit so background sky pixels cannot mask or dominate the peak.
            f32 peak = 0.0f;
            for (u32 y = h / 4u; y < (3u * h) / 4u; ++y)
            {
                for (u32 x = w / 8u; x < (7u * w) / 8u; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * w + x) * 4u;
                    const f32 vx = velocity[idx + 0];
                    const f32 vy = velocity[idx + 1];
                    EXPECT_TRUE(std::isfinite(vx) && std::isfinite(vy));
                    peak = std::max(peak, std::max(std::abs(vx), std::abs(vy)));
                }
            }
            outPeak = peak;
        }

        std::optional<ProjectIsolation::ScopedProjectRestore> m_ProjectGuard;
        std::optional<ProjectIsolation::ScopedMemoryAssetGuard> m_MemoryAssetGuard;
        Entity m_InlineEntity;
        Entity m_AssetEntity;
        Ref<InstancePlacementAsset> m_PlacementAsset;
    };

    class InstancedRebaseVisualEvidence : public InstancedRebaseFixtureBase,
                                          public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] RenderingPath TargetRenderingPath() const override
        {
            return GetParam();
        }
        void CheckReorderedMotion(bool compute, bool hiZ = false);
    };

    class InstancedRebaseRendererContract : public InstancedRebaseFixtureBase
    {
    };

    TEST_P(InstancedRebaseVisualEvidence, InlineAndAssetBatchesStayPutWithNoVelocitySpikeAcrossRebase)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        const std::string baseName = TestRenderBackend::EvidenceName("InstancedRebase") + PathName(GetParam());

        const glm::vec3 authoredAsset0 = glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]);

        // Settle two frames BEFORE rebase so GPU Scene pose history and
        // GPUScene hold the pre-rebase 50 km coordinates.
        RunFrames(2);
        std::vector<u8> before;
        u32 bw = 0;
        u32 bh = 0;
        ASSERT_TRUE(ReadbackComposite(before, bw, bh));
        ASSERT_EQ(bw, kSize);
        ASSERT_EQ(bh, kSize);
        WriteEvidence(baseName + "_Before", before);

        // Rebase the world back to the origin.
        GetScene().RebaseOrigin(-kFarCenter);

        // Run EXACTLY ONE frame after the rebase so any unshifted PrevTransform
        // or stale _MergedCache shows up immediately in both pixels and velocity.
        RunFrames(1);
        std::vector<u8> after;
        u32 aw = 0;
        u32 ah = 0;
        ASSERT_TRUE(ReadbackComposite(after, aw, ah));
        ASSERT_EQ(aw, kSize);
        ASSERT_EQ(ah, kSize);
        WriteEvidence(baseName + "_After", after);

        // Verify the GPU-culled route ran on the 1156-instance asset batch.
        EXPECT_GE(Renderer3D::GetStats().GPUCulledInstanceBatches, 1u)
            << "expected GPU-culled instanced submission to execute for the 1156-instance asset batch";

        // Verify both fields are still visibly rendered in the right colours
        // (left: red/green inline; right: blue/yellow asset-backed).
        const f32 halfWidth = kCameraDistance * std::tan(glm::radians(30.0f));
        const f32 fieldPixels = kFieldSpan / (2.0f * halfWidth) * static_cast<f32>(kSize);
        const auto quarter = static_cast<u32>(fieldPixels * 0.25f);
        const auto halfExt = static_cast<u32>(fieldPixels * 0.125f);
        const u32 row = kSize / 2u;

        const glm::vec3 redProbe = MeanRgb(after, kSize / 4u - quarter, row, halfExt);
        const glm::vec3 greenProbe = MeanRgb(after, kSize / 4u + quarter, row, halfExt);
        const glm::vec3 blueProbe = MeanRgb(after, 3u * kSize / 4u - quarter, row, halfExt);
        const glm::vec3 yellowProbe = MeanRgb(after, 3u * kSize / 4u + quarter, row, halfExt);

        EXPECT_GT(redProbe.r, redProbe.g + 40.0f) << "inline red half missing after rebase";
        EXPECT_GT(greenProbe.g, greenProbe.r + 40.0f) << "inline green half missing after rebase";
        EXPECT_GT(blueProbe.b, blueProbe.r + 40.0f) << "asset-backed blue half missing after rebase";
        EXPECT_GT(std::min(yellowProbe.r, yellowProbe.g), yellowProbe.b + 40.0f)
            << "asset-backed yellow half missing after rebase";

        // No visible pop across the rebase boundary.
        const f64 rmse = Rgba8Rmse(before, after);
        OLO_CORE_INFO("InstancedRebaseVisualEvidence ({}): RMSE before-vs-after={:.3f}", baseName, rmse);
        EXPECT_LT(rmse, 5.0) << "visible pop after RebaseOrigin on " << baseName << " (RMSE=" << rmse << ")";

        // No shift-sized velocity on the very first frame after the rebase.
        f32 peakVelocity = -1.0f;
        ASSERT_NO_FATAL_FAILURE(ReadVelocityPeak(peakVelocity));
        OLO_CORE_INFO("InstancedRebaseVisualEvidence ({}): post-rebase peak velocity={:.6f}", baseName, peakVelocity);
        EXPECT_LT(peakVelocity, 1.0e-3f) << "shift-sized velocity leaked into frame after RebaseOrigin on " << baseName;

        // Shared placement asset remained untouched world-space data.
        const glm::vec3 asset0After = glm::vec3(m_PlacementAsset->GetInstances()[0].Transform[3]);
        EXPECT_NEAR(asset0After.x, authoredAsset0.x, 1e-3f);
        EXPECT_NEAR(asset0After.y, authoredAsset0.y, 1e-3f);
        EXPECT_NEAR(asset0After.z, authoredAsset0.z, 1e-3f);
    }

    void InstancedRebaseVisualEvidence::CheckReorderedMotion(bool compute, bool hiZ)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        auto& post = Renderer3D::GetPostProcessSettings();
        post.TAAEnabled = true;
        post.Upscale = UpscaleMode::Off;
        Renderer3D::GetRendererSettings().HZBOcclusionCullingEnabled = hiZ;
        Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 1;
        Renderer3D::ApplyRendererSettings();
        auto& batch = m_InlineEntity.GetComponent<InstancedMeshComponent>();
        if (compute)
        {
            const f32 halfWidth = kCameraDistance * std::tan(glm::radians(30.0f));
            const auto dense = BuildWallInstances(kFarCenter + glm::vec3(-0.5f * halfWidth, 0.0f, 0.0f), kAssetGrid, kRed, kGreen);
            batch.Instances.Reset();
            batch.Instances.Append(dense.data(), static_cast<i32>(dense.size()));
            batch.UseGPUSceneHistory = true;
            batch.InvalidateMergedCache();
        }
        else
        {
            // The culled asset wall's draws count too. Without it, every
            // consumed draw below comes from the CPU route.
            GetScene().DestroyEntity(m_AssetEntity);
        }
        RunFrames(4);
        ASSERT_TRUE(Renderer3D::IsEngineTAAWanted());
        ASSERT_EQ(Renderer3D::GetRetainedOcclusionHZB().IsUsable(), hiZ);
        auto& profiler = RendererProfiler::GetInstance();
        struct RestoreRecording
        {
            RendererProfiler& Profiler;
            bool Recording = Profiler.IsRecordingInstancedDraws();
            ~RestoreRecording()
            {
                Profiler.SetRecordInstancedDraws(Recording);
            }
        } restoreRecording{ profiler };
        profiler.SetRecordInstancedDraws(true);
        const auto name = TestRenderBackend::EvidenceName(compute ? "ComputeInstanceHistory" : "InstanceHistory") +
                          PathName(GetParam()) + (hiZ ? "_HiZ" : "");
        const auto capture = [&](const char* suffix, f32& peak)
        {
            RunFrames(1);
            EXPECT_GE(Renderer3D::GetGPUSceneLinkedDrawCount(), static_cast<u32>(batch.Instances.Num()));
            EXPECT_EQ(Renderer3D::GetGPUSceneUnlinkedDrawCount(), 0u);
            EXPECT_EQ(Renderer3D::GetStats().OcclusionPhase2Batches, hiZ ? 2u : 0u);
            if (compute)
            {
                const auto& stats = Renderer3D::GetStats();
                EXPECT_GE(stats.LinkedCullBatches, 2u);
                EXPECT_EQ(stats.FallbackCullBatches, 0u);
                // Both walls take this route, so each culled replay is one
                // consumed draw: either occlusion phase, prepass or colour.
                const auto& records = profiler.GetInstancedDrawRecords();
                const auto culledDraws = static_cast<u32>(std::ranges::count_if(
                    records, [](const auto& record)
                    { return record.m_Source == "Scene (GPU cull)"; }));
                EXPECT_GE(culledDraws, stats.LinkedCullBatches + stats.OcclusionPhase2Batches);
                EXPECT_EQ(profiler.GetCurrentFrameData().m_GPUSceneConsumedDraws, culledDraws);
            }
            else
            {
                EXPECT_EQ(Renderer3D::GetStats().GPUCulledInstanceBatches, 0u);
                EXPECT_GT(CommandDispatch::GetGPUSceneConsumedDrawCount(), 0u);
            }
            EXPECT_EQ(CommandDispatch::GetGPUSceneFallbackDrawCount(), 0u);
            ASSERT_NO_FATAL_FAILURE(ReadVelocityPeak(peak));
            std::vector<u8> pixels;
            u32 width = 0, height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, kSize);
            ASSERT_EQ(height, kSize);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(kSize) * kSize * 4u);
            WriteEvidence(name + suffix, pixels);
        };

        // Move every source to another slot without moving a single cube.
        // A slot-based history reports a wall's width of motion here.
        std::reverse(batch.Instances.GetData(), batch.Instances.GetData() + batch.Instances.Num());
        batch.InvalidateMergedCache();
        f32 reordered = 0, moved = 0, held = 0;
        ASSERT_NO_FATAL_FAILURE(capture("_Reordered", reordered));
        for (auto& instance : batch.Instances)
            instance.Transform[3].x += 0.25f;
        batch.InvalidateMergedCache();
        ASSERT_NO_FATAL_FAILURE(capture("_Moved", moved));
        ASSERT_NO_FATAL_FAILURE(capture("_Held", held));
        OLO_CORE_INFO("{} TAA peak velocity reordered={} moved={} held={}", name, reordered, moved, held);
        EXPECT_LT(reordered, 1.0e-3f);
        EXPECT_GT(moved, 0.01f);
        EXPECT_LT(moved, 0.1f);
        EXPECT_LT(held, 1.0e-3f);
    }

    TEST_P(InstancedRebaseVisualEvidence, ReorderedPlacementsKeepMotionByStableIdentity)
    {
        CheckReorderedMotion(false);
    }

    TEST_P(InstancedRebaseVisualEvidence, ComputeCompactionKeepsReorderedPlacementMotion)
    {
        CheckReorderedMotion(true);
    }

    // Both walls stay visible. This exercises phase-one motion with Hi-Z
    // and checks the phase-two handoff, without requiring disocclusion.
    TEST_P(InstancedRebaseVisualEvidence, HiZPhaseOneKeepsReorderedPlacementMotion)
    {
        CheckReorderedMotion(true, true);
    }

    TEST_P(InstancedRebaseVisualEvidence, ModelMotionReachesVelocityOnBothSubmissionBranches)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        auto& post = Renderer3D::GetPostProcessSettings();
        post.TAAEnabled = true;
        post.Upscale = UpscaleMode::Off;
        Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 1;
        Renderer3D::ApplyRendererSettings();

        // The two walls stay still. Only the forty-submesh model in front
        // of them can contribute a step to the velocity attachment.
        const auto path = (std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/tests/state-machine/MultiMeshField40.gltf").string();
        const auto model = Ref<Model>::Create(path);
        ASSERT_TRUE(model);
        ASSERT_EQ(model->GetMeshCount(), 40u);
        Entity field = GetScene().CreateEntity("MovingField");
        field.AddComponent<ModelComponent>(model, path);
        auto& transform = field.GetComponent<TransformComponent>();
        transform.SetRotationEuler({ glm::radians(90.0f), 0.0f, 0.0f });
        transform.Scale = glm::vec3(0.75f);
        const auto fieldId = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(field)));
        auto* geometry = Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry);
        ASSERT_NE(geometry, nullptr);
        auto& bucket = geometry->GetCommandBucket();
        struct RestoreSubmission
        {
            CommandBucket& Bucket;
            CommandBucketConfig Config;
            bool Serial = Levers::SerialMeshSubmission();
            ~RestoreSubmission()
            {
                Bucket.SetConfig(Config);
                Levers::SetSerialMeshSubmission(Serial);
            }
        } restore{ bucket, bucket.GetConfig() };
        auto config = restore.Config;
        config.EnableBatching = false;
        bucket.SetConfig(config);

        for (const bool serial : { false, true })
        {
            const auto name = TestRenderBackend::EvidenceName("ModelHistory") + PathName(GetParam()) +
                              (serial ? "_Serial" : "_Parallel");
            SCOPED_TRACE(name);
            Levers::SetSerialMeshSubmission(serial);
            transform.Translation = kFarCenter + glm::vec3(0.0f, 0.0f, 2.0f);
            RunFrames(4);
            ASSERT_TRUE(Renderer3D::IsEngineTAAWanted());
            transform.Translation.x += 0.25f;
            RunFrames(1);
            EXPECT_EQ(Renderer3D::GetStats().ParallelSubmittedMeshes, serial ? 0u : 40u);
            ASSERT_EQ(Renderer3D::GetGPUSceneUnlinkedDrawCount(), 0u);
            EXPECT_EQ(CommandDispatch::GetGPUSceneFallbackDrawCount(), 0u);
            // A peak alone could come from just one surviving submesh. Walk
            // actual packets so a staged link lost at submission fails too.
            std::unordered_set<u32> modelSlots;
            u32 packets = 0;
            for (const CommandPacket* packet : bucket.GetSortedCommands())
            {
                if (!packet || packet->GetCommandType() != CommandType::DrawMesh)
                    continue;
                const auto* cmd = packet->GetCommandData<DrawMeshCommand>();
                if (cmd->entityID != fieldId)
                    continue;
                ++packets;
                const auto* link = Renderer3D::GetGPUSceneDrawLink(cmd->gpuSceneDrawLink);
                ASSERT_TRUE(link && link->m_Resolved);
                EXPECT_EQ(link->m_InstanceKey.m_EntityId, static_cast<u64>(field.GetUUID()));
                modelSlots.insert(link->m_Instance.m_Index);
                EXPECT_NEAR(link->m_CurrentTransform[3].x - link->m_PreviousTransform[3].x, 0.25f, 1.0e-4f);
            }
            EXPECT_EQ(packets, model->GetMeshCount());
            EXPECT_EQ(modelSlots.size(), model->GetMeshCount());
            f32 moved = 0, held = 0;
            ASSERT_NO_FATAL_FAILURE(ReadVelocityPeak(moved));
            std::vector<u8> pixels;
            u32 width = 0, height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, kSize);
            ASSERT_EQ(height, kSize);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(kSize) * kSize * 4u);
            WriteEvidence(name, pixels);
            RunFrames(1);
            ASSERT_NO_FATAL_FAILURE(ReadVelocityPeak(held));
            OLO_CORE_INFO("{} TAA peak velocity moved={} held={}", name, moved, held);
            EXPECT_GT(moved, 0.01f);
            EXPECT_LT(moved, 0.1f);
            EXPECT_LT(held, 1.0e-3f);
        }
    }

    INSTANTIATE_TEST_SUITE_P(
        AllPaths,
        InstancedRebaseVisualEvidence,
        ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
        [](const ::testing::TestParamInfo<RenderingPath>& info)
        { return PathName(info.param); });

    TEST_F(InstancedRebaseRendererContract, PoseHistoryResetGenerationAdvancesPastRebasesOnResetFrameSequences)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        // Frame 1 executes the SetUp ResetFrameSequences() and binds GPUScene ownership.
        RunFrames(1);
        const u64 afterFirstFrame = Renderer3D::GetLastPoseHistoryResetFrame();

        // Two rebases advance the reset token past the physical frame serial by +2.
        GetScene().RebaseOrigin(glm::vec3{ -1024.0f, 0.0f, 0.0f });
        GetScene().RebaseOrigin(glm::vec3{ -1024.0f, 0.0f, 0.0f });
        const u64 afterRebases = Renderer3D::GetLastPoseHistoryResetFrame();
        ASSERT_GT(afterRebases, afterFirstFrame);

        // Advance one frame without a sequence reset (serial is now +1).
        RunFrames(1);

        // Now request a sequence reset and run one more frame (serial is now +2).
        // If PrepareFrame assigns the physical frame serial directly, it collides
        // with `afterRebases` and CrowdRenderer misses the reset.
        Renderer3D::ResetFrameSequences();
        RunFrames(1);
        const u64 afterSequenceReset = Renderer3D::GetLastPoseHistoryResetFrame();
        EXPECT_GT(afterSequenceReset, afterRebases)
            << "ResetFrameSequences collided with an earlier rebase reset generation (" << afterSequenceReset
            << " vs " << afterRebases << ")";

        // A scene reset must also advance strictly beyond the previous generation.
        Renderer3D::ResetSceneState();
        RunFrames(1);
        EXPECT_GT(Renderer3D::GetLastPoseHistoryResetFrame(), afterSequenceReset)
            << "ResetSceneState did not produce a distinct pose-history reset generation";
    }

    TEST_F(InstancedRebaseRendererContract, FrozenCullingCameraRebasesWithSceneAndKeepsInstancesVisible)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        struct ScopedUnfreeze
        {
            ~ScopedUnfreeze()
            {
                Renderer3D::SetCullingCameraFrozen(false);
            }
        } unfreezeGuard;

        // Render two frames at kFarCenter, then freeze the culling camera.
        RunFrames(2);
        std::vector<u8> before;
        u32 bw = 0;
        u32 bh = 0;
        ASSERT_TRUE(ReadbackComposite(before, bw, bh));

        Renderer3D::SetCullingCameraFrozen(true);
        ASSERT_TRUE(Renderer3D::IsCullingCameraFrozen());

        const glm::vec3 cullPosBefore = Renderer3D::GetCullViewPosition();
        const glm::mat4 cullViewBefore = Renderer3D::GetCullViewMatrix();
        const glm::mat4 cullVPBefore = Renderer3D::GetCullViewProjectionMatrix();
        const glm::vec4 viewPointBefore = cullViewBefore * glm::vec4(kFarCenter, 1.0f);
        const glm::vec4 clipPointBefore = cullVPBefore * glm::vec4(kFarCenter, 1.0f);

        // Even if a sequence reset is pending, the frozen culling camera must still rebase.
        Renderer3D::ResetFrameSequences();
        GetScene().RebaseOrigin(-kFarCenter);

        const glm::vec3 cullPosAfter = Renderer3D::GetCullViewPosition();
        const glm::vec3 expectedPos = cullPosBefore - kFarCenter;
        EXPECT_NEAR(cullPosAfter.x, expectedPos.x, 1e-2f);
        EXPECT_NEAR(cullPosAfter.y, expectedPos.y, 1e-2f);
        EXPECT_NEAR(cullPosAfter.z, expectedPos.z, 1e-2f);

        const glm::vec4 viewPointAfter = Renderer3D::GetCullViewMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        EXPECT_NEAR(viewPointAfter.x, viewPointBefore.x, 1e-2f);
        EXPECT_NEAR(viewPointAfter.y, viewPointBefore.y, 1e-2f);
        EXPECT_NEAR(viewPointAfter.z, viewPointBefore.z, 1e-2f);

        const glm::vec4 clipPointAfter = Renderer3D::GetCullViewProjectionMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        EXPECT_NEAR(clipPointAfter.x, clipPointBefore.x, 1e-2f);
        EXPECT_NEAR(clipPointAfter.y, clipPointBefore.y, 1e-2f);
        EXPECT_NEAR(clipPointAfter.z, clipPointBefore.z, 1e-2f);
        EXPECT_NEAR(clipPointAfter.w, clipPointBefore.w, 1e-2f);

        EXPECT_TRUE(Renderer3D::GetViewFrustum().IsSphereVisible(glm::vec3(0.0f), 1.0f))
            << "frozen culling frustum remained at pre-rebase coordinates";

        // Render while STILL frozen: both instanced batches must remain visible
        // rather than getting culled against the pre-rebase frustum at 50 km.
        RunFrames(1);
        std::vector<u8> after;
        u32 aw = 0;
        u32 ah = 0;
        ASSERT_TRUE(ReadbackComposite(after, aw, ah));
        const f64 rmse = Rgba8Rmse(before, after);
        EXPECT_LT(rmse, 5.0) << "frozen culling camera culled rebased instanced batches (RMSE=" << rmse << ")";
    }

    TEST(InstancedRebaseVisualEvidenceCleanup, TearDownRemovesPlacementAssetWhenReusingActiveProject)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("reused-project"), "ReusedProject"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        const sizet placementAssetsBefore =
            Project::GetAssetManager()->GetAllAssetsWithType(AssetType::InstancePlacement).size();

        struct ProbeFixture final : InstancedRebaseFixtureBase
        {
            void TestBody() override {}
            void RunSetUp()
            {
                SetUp();
            }
            void RunTearDown()
            {
                TearDown();
            }
        };

        ProbeFixture probe;
        bool tornDown = false;
        struct ScopedProbeTearDown
        {
            ProbeFixture& Fixture;
            bool& Done;
            ~ScopedProbeTearDown()
            {
                if (!Done)
                {
                    Fixture.RunTearDown();
                    Done = true;
                }
            }
        } probeGuard{ probe, tornDown };

        probe.RunSetUp();
        const sizet placementAssetsDuring =
            Project::GetAssetManager()->GetAllAssetsWithType(AssetType::InstancePlacement).size();
        ASSERT_GT(placementAssetsDuring, placementAssetsBefore)
            << "expected BuildScene to register m_PlacementAsset in the reused asset manager";

        probe.RunTearDown();
        tornDown = true;
        const sizet placementAssetsAfter =
            Project::GetAssetManager()->GetAllAssetsWithType(AssetType::InstancePlacement).size();
        EXPECT_EQ(placementAssetsAfter, placementAssetsBefore)
            << "TearDown leaked memory-only InstancePlacementAsset into reused asset manager";
    }
} // namespace OloEngine::Tests
