// OLO_TEST_LAYER: L8
// One fresh, module-enabled process per cell. See capture-amd-kestrel.py.
#include "OloEnginePCH.h"

#include "BusyViewProfile.h"
#include "MountainEvidence.h"
#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Memory/GenericPlatformMemory.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkCapture.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkManifest.h"
#include "OloEngine/Renderer/Benchmark/ResolvedFrameTrace.h"
#include "OloEngine/Renderer/Crowd/CrowdRenderer.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "TestPaths.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#endif

#include <glad/gl.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

namespace OloEngine::Tests
{
    namespace
    {
        namespace Stress = Kestrel::Stress;
        using Json = nlohmann::json;
        using Clock = std::chrono::steady_clock;

        u64 ArenaOverflows()
        {
#if OLO_WITH_VULKAN
            if (TestRenderBackend::IsVulkanProcess())
                return VulkanFrameArena::Get().GetOverflowCount();
#endif
            return 0;
        }

        Json Memory()
        {
            const auto report = RendererMemoryTracker::GetInstance().BuildReport();
            auto rows = Json::array();
            for (const auto& owner : report.Owners)
                rows.push_back({ { "owner", owner.Owner.ToStdString() }, { "gpuBytes", owner.GpuLiveBytes + owner.GpuRetiringBytes }, { "gpuPeakBytes", owner.GpuPeakBytes }, { "gpuSuballocatedBytes", owner.GpuSuballocatedBytes }, { "cpuBytes", owner.CpuLiveBytes + owner.CpuRetiringBytes } });
            auto heaps = Json::array();
            for (const auto& heap : report.Observation.Heaps)
                if (heap.DeviceLocal)
                    heaps.push_back({ { "bytes", heap.UsageBytes }, { "budget", heap.BudgetBytes } });
            return { { "owners", rows }, { "deviceLocalHeaps", heaps }, { "trackedPeakBytes", report.Gpu.WindowPeakBytes }, { "rssPeakBytes", FPlatformMemory::GetStats().PeakUsedPhysical } };
        }

        // The names of scripts/perf/busy_view.py's CROWD_PATH, and OLO_CROWD_PATH's.
        std::string CrowdPathName(CrowdDrawPath path)
        {
            switch (path)
            {
                case CrowdDrawPath::PoseStore:
                    return "store";
                case CrowdDrawPath::ClipBatches:
                    return "clips";
                case CrowdDrawPath::ClipBatchesNearBones:
                    return "clips-near-bones";
            }
            return "unknown";
        }

        // A BeginFrame publishes the preceding CPU frame, including its
        // post-submit wait. Keep that identity independent of GPU latency.
        void Complete(Json& row, const Benchmark::MeasuredFrame& sample)
        {
            const auto& profiler = RendererProfiler::GetInstance();
            row["cpuId"] = profiler.GetLastCompletedFrameNumber();
            row["rendererIntervalMs"] = profiler.GetLastCompletedFrameData().m_FrameTime;
            row["rendererCpuMs"] = sample.CpuMs;
            row["fenceMs"] = sample.FenceWaitMs;
            row["presentMs"] = sample.PresentWaitMs;
            row["draws"] = sample.DrawCalls;
            row["animatedSubmissionMs"] = sample.AnimatedSubmissionMs;
            row["submitted"] = sample.CrowdMembersSubmitted;
            row["crowdInputBytes"] = profiler.GetLastCompletedFrameData().m_CrowdInputBytes;
            row["crowdPath"] = CrowdPathName(CrowdRenderer::GetDrawPath());
        }

        Json Timers(const GPUPassTimerPool::FrameTimings& sample, bool profile)
        {
            auto passes = Json::object();
            auto nested = Json::object();
            for (const auto& pass : sample.Passes)
                if (!pass.IsSubPass || profile)
                {
                    auto& target = pass.IsSubPass ? nested : passes;
                    const auto name = pass.Name.ToStdString();
                    if (!pass.Sample.IsValid())
                        target[name] = nullptr;
                    else if (!target.contains(name))
                        target[name] = pass.Sample.GpuMs;
                    else if (target[name].is_number())
                        target[name] = target[name].get<f64>() + pass.Sample.GpuMs;
                }
            Json row{ { "gpuId", sample.FrameNumber }, { "gpuMs", sample.Frame.IsValid() ? Json(sample.Frame.GpuMs) : Json(nullptr) }, { "status", ToString(sample.Frame.Status) }, { "passes", std::move(passes) } };
            if (profile)
                row["nestedMs"] = std::move(nested);
            return row;
        }

        Json Foliage(const Benchmark::MeasuredFrame& sample)
        {
            return { { "foliageId", sample.FoliageCullStatsValid ? Json(sample.FoliageCullStatsFrame) : Json(nullptr) },
                     { "foliageDropped", sample.FoliageCullStatsValid ? Json(sample.FoliageCullDropped) : Json(nullptr) } };
        }

        Json Hardware()
        {
#if OLO_WITH_VULKAN
            if (TestRenderBackend::IsVulkanProcess())
            {
                VkPhysicalDeviceProperties info{};
                vkGetPhysicalDeviceProperties(VulkanDevice::Get()->GetPhysicalDevice(), &info);
                return { { "gpu", std::string(info.deviceName) }, { "driver", std::to_string(info.driverVersion) } };
            }
#endif
            return { { "gpu", std::string(reinterpret_cast<const char*>(glGetString(GL_RENDERER))) },
                     { "driver", std::string(reinterpret_cast<const char*>(glGetString(GL_VERSION))) } };
        }
    } // namespace

    class KestrelStressEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void SetUp() override
        {
            const auto input = Env::Get("OLO_KESTREL_CELL");
            if (!input)
                GTEST_SKIP() << "run one stress cell per fresh process with capture-amd-kestrel.py";
            std::ifstream file(*input);
            m_Cell = Json::parse(file);
            ASSERT_TRUE(GameModuleHost::RegisterLinkedModule("Kestrel", &RegisterGameModule));
            ASSERT_TRUE(Project::Load(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Kestrel.oloproj"));
            m_Attached = true;
            RendererAttachedTest::SetUp();
        }

        void TearDown() override
        {
            CrowdRenderer::SetDrawPath(m_CrowdPath);
            if (m_Attached)
                RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            std::string error;
            const auto file = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/benchmark/manifests/kestrel-stress.yaml";
            const auto manifest = Benchmark::LoadBenchmarkManifest(file, error);
            ASSERT_TRUE(manifest) << error;
            ASSERT_EQ(manifest->ScenePath.ToView(), Stress::ScenePath);
            ASSERT_EQ(manifest->Seed, Stress::Seed);
            ASSERT_NEAR(manifest->FixedDtSeconds, Stress::FixedStep, 1e-8f);
            ASSERT_EQ(manifest->Width, 1920u);
            ASSERT_EQ(manifest->Height, 1080u);
            ASSERT_EQ(manifest->Cameras.Num(), 7);
            for (const auto& camera : manifest->Cameras)
            {
                const auto pose = Stress::Camera(camera.Id.ToView(), 0, 1);
                ASSERT_NEAR(glm::distance(pose.Position, camera.Position), 0.0f, 0.01f);
                ASSERT_NEAR(pose.Yaw, camera.YawDegrees, 0.001f);
                ASSERT_NEAR(pose.Pitch, camera.PitchDegrees, 0.001f);
                ASSERT_NEAR(70.0f, camera.FovDegrees, 0.001f);
            }
            EnableRendering(manifest->Width, manifest->Height);
            ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                               { ASSERT_TRUE(SceneSerializer(GetSceneRef()).Deserialize(Project::GetAssetDirectory() / Stress::ScenePath)); }));
            m_Arm = m_Cell.at("arm").get<std::string>();
            m_Pose = m_Cell.at("pose").get<std::string>();
            const auto mode = m_Cell.at("mode").get<std::string>();
            const auto speed = m_Cell.at("speed").get<u32>();
            const auto population = m_Cell.at("population").get<u32>();
            // Pin terrain exactly as on the first direct runtime step. No
            // Application or window is available to OnRuntimeStart here.
            RunFrames(1);
            RunInFrame([&]()
                       { m_Run.Start(GetScene(), { m_Arm, population, speed }); });
            Renderer3D::GetSnowSettings() = GetScene().GetSnowSettings();
            Renderer3D::GetSnowAccumulationSettings() = GetScene().GetSnowAccumulationSettings();
            Renderer3D::GetPrecipitationSettings() = GetScene().GetPrecipitationSettings();
            auto& settings = Renderer3D::GetRendererSettings();
            auto& post = Renderer3D::GetPostProcessSettings();
            const auto tier = m_Cell.at("preset") == "Ultra" ? GetPresetSettings(QualityPreset::Ultra) : Project::GetActive()->GetConfig().QualityTiering;
            auto shadows = Renderer3D::GetShadowMap().GetSettings();
            ApplyTieringToSettings(tier, post, shadows);
            ApplyTieringToRendererSettings(tier, settings);
            m_Probe = m_Cell.value("probe", "");
            if (m_Probe == "NoGuestShadows")
                BusyView::DisableGuestShadows(GetScene());
            if (m_Probe == "AllGuestShadowCascades")
                BusyView::EnableAllGuestShadowCascades(GetScene());
            if (m_Probe == "NoShadows")
                shadows.Enabled = false;
            if (m_Probe == "HalfResolution")
                shadows.Resolution /= 2;
            if (m_Probe == "RayRecords")
                m_RayRecords.emplace();
            if (m_Probe == "ClipBatches")
                CrowdRenderer::SetDrawPath(CrowdDrawPath::ClipBatches);
            if (m_Probe == "ClipBatchesNearBones")
                CrowdRenderer::SetDrawPath(CrowdDrawPath::ClipBatchesNearBones);
            Renderer3D::GetShadowMap().SetSettings(shadows);
            Benchmark::ApplyManifestRendererState(*manifest);
            settings.Path = GetParam();
            settings.Deferred.MSAASampleCount = mode == "msaa4" ? 4u : 1u;
            post.Upscale = mode == "spatial" || mode == "temporal" ? UpscaleMode::Quality : UpscaleMode::Off;
            post.Technique = mode == "temporal" ? UpscalerTechnique::Temporal : UpscalerTechnique::Spatial;
            Renderer3D::ApplyRendererSettings();
            if (mode == "scale67")
                Renderer3D::SetRenderScale(0.67f);
            m_Warmup = manifest->WarmupFrames;
        }

        bool m_Attached = false;
        Json m_Cell;
        Stress::Run m_Run;
        std::string m_Arm, m_Pose, m_Probe;
        // The "before" side of #2167 in the same binary.
        std::optional<Renderer3D::ScopedRayTracingRequest> m_RayRecords;
        CrowdDrawPath m_CrowdPath = CrowdRenderer::GetDrawPath(); // to give back (#1928)
        u32 m_Warmup = 0;
    };

    TEST_P(KestrelStressEvidence, Capture)
    {
        const auto count = m_Cell.at("frames").get<u32>();
        ASSERT_GT(count, 0u);
        auto& tracker = RendererMemoryTracker::GetInstance();
        const auto output = std::filesystem::path(m_Cell.at("output").get<std::string>());
        ASSERT_FALSE(std::filesystem::exists(output));
        std::ofstream out(output);
        ASSERT_TRUE(out);
        const std::string backend = TestRenderBackend::IsVulkanProcess() ? "vulkan" : "opengl";
        ASSERT_EQ(backend, m_Cell.at("backend").get<std::string>());
        ASSERT_EQ(std::string(MountainEvidence::PathName(GetParam())), m_Cell.at("path").get<std::string>());
        const auto fingerprint = GameModuleHost::GetActiveContentFingerprint();
        ASSERT_TRUE(fingerprint);
        const auto initial = m_Run.Counts();
        for (u32 i = 0; i < m_Warmup; ++i)
        {
            m_Run.Prime(GetScene(), Stress::Camera(m_Pose, 0, count));
            RunFramesInFlight(1);
        }
        const auto& resolution = Renderer3D::GetUpscaleResolution();
        const auto first = Benchmark::SnapshotTimingValidity();
        const auto beforeCpu = RendererProfiler::GetInstance().GetCurrentFrameNumber();
        const auto start = m_Run.Counts();
        ASSERT_EQ(initial.Second, start.Second);
        ASSERT_EQ(initial.Events, start.Events);
        const auto path = MountainEvidence::PathName(Renderer3D::GetRendererSettings().Path);
        const Json header{
            { "beforeFoliage", GPUReadbackStats::GetFrameIndex() },
            { "schema", 1 },
            { "buildId", BuildInfo::GetBuildId() },
            { "dirty", BuildInfo::IsWorkingTreeDirty() },
            { "commit", BuildInfo::GetGitHash() },
            { "request", m_Cell },
            { "scene", std::filesystem::path(GetScene().GetName()).stem().string() },
            { "seed", Stress::Seed },
            { "backend", backend },
            { "path", path },
            { "hardware", Hardware() },
            { "warmup", m_Warmup },
            { "fixedDtSeconds", Stress::FixedStep },
            { "fingerprint", fingerprint->ToString() },
            { "beforeGpu", first.CurrentFrameId },
            { "beforeCpu", beforeCpu },
            { "startSecond", start.Second },
            { "startEvents", start.Events },
            { "requestedRate", start.RequestedRate },
            { "renderScale", Renderer3D::GetRenderScale() },
            { "samples", resolution.SceneSampleCount },
            { "upscaler", TemporalUpscalePolicy::ToToken(resolution.Result.Resolved) },
            { "fallback", TemporalUpscalePolicy::ToToken(resolution.Result.Fallback) }
        };
        out << header.dump() << '\n';
        tracker.BeginPeakWindow();
        Json frames = Json::array();
        Json timers = Json::array();
        const bool profile = !m_Probe.empty();
        PerformanceProfiler profiler;
        std::optional<ScopedHeadlessProfiler> binding;
        auto& ring = profiler.GetCpuScopeRing();
        if (profile)
        {
            ASSERT_LE(count, 512u);
            ring.Arm(std::max(2u, count), 2048);
            binding.emplace(profiler);
            ASSERT_EQ(GetGlobalPerformanceProfiler(), &profiler);
        }
        const Benchmark::ResolvedFrameTrace trace([&](const auto& frame)
                                                  { timers.push_back(Timers(frame, profile)); });
        // The profiler's BeginFrame is inside rendering, after simulation.
        // Our boundary precedes both. Include the cost of the same sampling
        // code in every arm and keep the uninstrumented work span separately.
        Clock::time_point previous;
        const auto closeInterval = [&](Clock::time_point now)
        {
            const auto ms = std::chrono::duration<f64, std::milli>(now - previous).count();
            frames.back()["completedMs"] = ms;
        };
        for (u32 i = 0; i < count; ++i)
        {
            const auto before = Benchmark::GroomFrameTick();
            const auto pose = Stress::Camera(m_Pose, i, count);
            const auto begin = Clock::now();
            if (i > 0)
                closeInterval(begin);
            previous = begin;
            if (profile)
                ring.BeginFrame(CpuScopeRing::NowNs());
            // OLO_PERF_SCOPE_AUTO is empty in this target: tests get no
            // OLO_RELEASE. The headless zone records whenever a profile binds.
            {
                const auto step = ScopedHeadlessProfiler::Zone("Stress::Step");
                if (m_Probe == "HoldClock")
                    m_Run.Prime(GetScene(), pose);
                else
                    m_Run.Step(GetScene(), pose, Stress::FixedStep);
            }
            {
                const auto render = ScopedHeadlessProfiler::Zone("Stress::Render");
                RunFramesInFlight(1);
            }
            if (profile)
            {
                ring.EndFrame(CpuScopeRing::NowNs(), {});
                profiler.EndFrame();
            }
            const auto wall = std::chrono::duration<f64, std::milli>(Clock::now() - begin).count();
            auto sample = Benchmark::SnapshotMeasuredFrame(m_Pose, i, wall);
            Benchmark::SnapshotSceneStreaming(GetScene(), sample, before);
            if (i > 0)
                Complete(frames.back(), sample);
            const auto& work = m_Run.Counts();
            const auto& scene = Renderer3D::GetGPUSceneStats();
            Json row;
            row["index"] = i;
            row["camera"] = pose.Name;
            row["workWallMs"] = wall;
            row["foliage"] = Foliage(sample);
            row["arenaOverflows"] = ArenaOverflows();
            row["trackedBytes"] = sample.GpuResidentBytes;
            row["rssBytes"] = FPlatformMemory::GetStats().UsedPhysical;
            row["sceneUploadBytes"] = scene.m_UploadBytes;
            row["instanceUploadBytes"] = scene.m_Instances.m_UploadBytes;
            row["extractionMs"] = scene.m_ExtractionTimeMs;
            // What the frame prepared for rays (#2167). The builds are counted
            // apart from what they hold: an empty TLAS is work too.
            const auto& rays = Renderer3D::GetRayTracingStats();
            row["sceneInstances"] = scene.m_Instances.m_Live;
            row["crowdRayRecords"] = scene.m_CrowdRayRecords;
            u64 bodyParts = 0;
            for (auto&& [entity, crowd, members, mesh] : GetScene().GetAllEntitiesWith<CrowdAnimationComponent, InstancedMeshComponent, MeshComponent>().each())
                bodyParts += static_cast<u64>(members.Instances.Num()) * static_cast<u64>(mesh.m_MeshSource->GetSubmeshes().Num());
            row["crowdBodyParts"] = bodyParts;
            row["tlasInstances"] = rays.Resident.TlasInstances;
            // The total cannot show that a guest is missing: other instances make
            // up for it. These two can: when no instance was refused and no
            // structure failed, every guest is in it.
            row["tlasSkipped"] = rays.Frame.InstancesSkipped;
            row["tlasComplete"] = Renderer3D::GetRayTracingScene().IsComplete();
            row["tlasBuilds"] = rays.Frame.TlasBuilds + rays.Frame.TlasUpdates;
            row["blasBuilds"] = rays.Frame.BlasBuilds + rays.Frame.BlasRefits;
            row["crowdMappingMs"] = m_Run.MappingMs();
            row["members"] = m_Run.Members();
            row["parallelMeshes"] = Renderer3D::GetStats().ParallelSubmittedMeshes;
            row["simMs"] = m_Run.World() ? Json(m_Run.SimulationMs()) : Json(nullptr);
            row["second"] = work.Second;
            row["events"] = work.Events;
            row["saturatedWindows"] = work.SaturatedWindows;
            row["active"] = work.Active();
            row["skiing"] = work.Skiing;
            row["deciding"] = work.Deciding;
            row["queued"] = work.Queued;
            row["riding"] = work.Riding;
            row["resting"] = work.Resting;
            row["arrived"] = work.Arrived;
            row["rides"] = work.Rides;
            row["revenueMinor"] = work.Revenue;
            frames.push_back(std::move(row));
        }
        closeInterval(Clock::now());
        binding.reset();

        // Preserve the last measured pose. Readback comes after the
        // completion boundary, or its wait would inflate the final interval.
        auto& renderer = RendererProfiler::GetInstance();
        const bool wasRecording = renderer.IsRecordingInstancedDraws();
        if (profile)
            renderer.SetRecordInstancedDraws(true);
        RunFramesInFlight(1);
        renderer.SetRecordInstancedDraws(wasRecording);
        auto boundary = Benchmark::SnapshotMeasuredFrame(m_Pose, count, 0);
        Benchmark::SnapshotSceneStreaming(GetScene(), boundary, Benchmark::GroomFrameTick());
        Complete(frames.back(), boundary);
        // Nothing traces rays on Forward, so nothing may be prepared for them
        // unless the RayRecords probe asks.
        if (GetParam() == RenderingPath::Forward)
        {
            for (const auto& row : frames)
            {
                if (m_RayRecords)
                {
                    // Every part of every guest: fewer would be a cheaper control.
                    EXPECT_GT(row["crowdBodyParts"].get<u64>(), row["members"].get<u64>());
                    EXPECT_EQ(row["crowdRayRecords"], row["crowdBodyParts"]) << "frame " << row["index"];
                    EXPECT_EQ(row["tlasSkipped"].get<u32>(), 0u) << "frame " << row["index"];
                    EXPECT_TRUE(row["tlasComplete"].get<bool>()) << "frame " << row["index"];
                    continue;
                }
                for (const char* work : { "crowdRayRecords", "tlasInstances", "tlasBuilds", "blasBuilds" })
                    EXPECT_EQ(row[work].get<u64>(), 0u) << work << " in frame " << row["index"];
            }
        }
        const auto memory = Memory();
        if (profile)
            BusyView::AttachTrace(profiler, frames);
        for (const auto& row : frames)
            out << row.dump() << '\n';
        const auto visibility = GetScene().ReadCrowdVisibilityCounts();
        std::vector<u8> pixels;
        u32 width = 0, height = 0;
        ASSERT_TRUE(ReadbackComposite(pixels, width, height));
        ASSERT_EQ(width, 1920u);
        ASSERT_EQ(height, 1080u);
        const auto name = TestRenderBackend::EvidenceName(m_Arm == "Full" ? "KestrelStress" : "KestrelStressOff") +
                          path + "_" + m_Pose;
        MountainEvidence::WriteFrame(name, pixels, width, height, Renderer3D::GetRenderScale());
        const auto census = profile ? BusyView::ShadowCensus(GetScene()) : Json(nullptr);
        // Timer and foliage readbacks trail submission. Drain without extending
        // the CPU window, changing pose or crediting another simulated tick.
        auto tail = Json::array({ Foliage(boundary) });
        for (u32 i = 0; i < 12; ++i)
        {
            const auto before = Benchmark::GroomFrameTick();
            RunFramesInFlight(1);
            auto sample = Benchmark::SnapshotMeasuredFrame(m_Pose, i, 0);
            Benchmark::SnapshotSceneStreaming(GetScene(), sample, before);
            tail.push_back(Foliage(sample));
        }
        const auto final = Benchmark::SnapshotTimingValidity();
        Json footer{ { "timers", timers }, { "tail", tail }, { "completed", count }, { "resolution", { width, height } }, { "visibility", visibility.Visible }, { "members", visibility.Members }, { "memory", memory }, { "image", name + ".png" }, { "droppedTimers", final.DroppedSlots - first.DroppedSlots }, { "unstamped", final.UnstampedFrames - first.UnstampedFrames }, { "digest", m_Run.World() ? Json(Kestrel::StateDigest::Compute(*m_Run.World()).ToString()) : Json(nullptr) } };
        if (profile)
            footer["shadows"] = census;
        out << footer.dump() << std::endl;
        ASSERT_TRUE(out);
        out.close();

        // A small scene after the busy one must not inherit the previous
        // world's member uploads (#2041). Keep this outside all timed rows.
        SetScene(Scene::Create());
        EnableRendering(1920, 1080);
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { ASSERT_TRUE(SceneSerializer(GetSceneRef()).Deserialize(Project::GetAssetDirectory() / "Scenes/KestrelShell.olo")); }));
        RunFrames(4);
        const auto& empty = RendererProfiler::GetInstance().GetLastCompletedFrameData();
        EXPECT_EQ(empty.m_CrowdMembersSubmitted, 0u);
        EXPECT_EQ(empty.m_CrowdInputBytes, 0u);
        EXPECT_EQ(GetScene().ReadCrowdVisibilityCounts().Members, 0u);
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, KestrelStressEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(MountainEvidence::PathName(info.param)); });
} // namespace OloEngine::Tests
