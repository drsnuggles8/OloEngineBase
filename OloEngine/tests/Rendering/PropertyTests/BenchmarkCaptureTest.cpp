// =============================================================================
// BenchmarkCaptureTest.cpp
//
// The deterministic benchmark-capture entry point for issue #974, gated behind
// `--olo-capture-manifest=<path>` exactly the way ShaderPackBakeTest gates the
// shader-pack bake: a capture is a TOOL RUN that writes a result directory as
// a side effect, not a correctness check that should run every suite
// invocation. (The test main() narrows the gtest filter to this case whenever
// the flag is present, so one flag gives a pure capture run.)
//
// What a run does — the contract docs/guides/renderer-benchmarks.md pins:
//   parse + validate the manifest → mount the real SandboxProject → seed the
//   RNG and freeze the mock clock at StartTimeSeconds → deserialize the scene
//   → apply the manifest's renderer-side settings + exposure → warm N frames
//   per camera, STEPPING the mock clock by FixedDtSeconds each frame (every
//   Time::GetTime()-derived clock advances identically run to run) → capture
//   every declared attachment at native resolution → write the
//   self-describing result directory (files + manifest echo + result.json).
//
// Determinism model: a capture is a fresh process rendering a fixed number of
// frames, so the free-running frame counters (stochastic index, TAA jitter,
// fog/cloud indices, DDGI frame index) hold identical values at the capture
// frame without reset plumbing. The proof is running the tool twice and
// diffing within the manifest's Tolerance.RepeatRmse.
//
// OLO_TEST_LAYER: plumbing
// =============================================================================

#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Task/Scheduler.h"
#include "ProcessRendererInit.h"

#include <gtest/gtest.h>
#include "RenderPropertyTest.h"
#include "TestOptions.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/FastRandom.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkCapture.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkManifest.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glad/gl.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace OloEngine;

namespace
{
    // The GpuContext init switches the process CWD to OloEditor/, but the
    // manifest path on the command line was typed against the INVOKING shell's
    // CWD (usually the repo root). Try it as given, then repo-root-relative.
    fs::path ResolveManifestPath(const std::string& given)
    {
        const fs::path direct(given);
        if (fs::exists(direct))
        {
            return direct;
        }
        if (const fs::path fromRepoRoot = fs::path("..") / given; fs::exists(fromRepoRoot))
        {
            return fromRepoRoot;
        }
        return {};
    }

    struct ScopedMockClock
    {
        explicit ScopedMockClock(f32 startSeconds)
        {
            Time::SetMockTime(startSeconds);
        }
        ~ScopedMockClock()
        {
            Time::ClearMockTime();
        }
        ScopedMockClock(const ScopedMockClock&) = delete;
        auto operator=(const ScopedMockClock&) -> ScopedMockClock& = delete;
    };
} // namespace

TEST(BenchmarkCapture, RunWhenRequested)
{
    const auto& opts = OloEngine::Tests::Options();
    if (opts.CaptureManifestPath.empty())
    {
        GTEST_SKIP() << "pass --olo-capture-manifest=<path> to run a benchmark capture "
                        "(the issue-#974 entry point; see docs/guides/renderer-benchmarks.md)";
    }

    // Explicit, test-binary-only negative control for the paired frame gate
    // (#1339). It changes measured wall latency, never the visual workload.
    u32 injectedDelayMs = 0;
    if (const auto value = Env::Get("OLO_CAPTURE_TEST_DELAY_MS"))
    {
        const auto parsed = std::from_chars(value->data(), value->data() + value->size(), injectedDelayMs);
        ASSERT_TRUE(parsed.ec == std::errc{} && parsed.ptr == value->data() + value->size() && injectedDelayMs <= 1000u)
            << "OLO_CAPTURE_TEST_DELAY_MS must be an integer in [0, 1000]";
    }
    RecordProperty("injected_wall_delay_ms", std::to_string(injectedDelayMs));
    if (injectedDelayMs > 0u)
    {
        std::printf("[BenchmarkCapture] NEGATIVE CONTROL: injecting %u ms per measured wall interval\n", injectedDelayMs);
    }

    // An explicitly REQUESTED capture must not skip-and-exit-0 on a headless
    // box — the caller asked for a result directory, so "no GPU" is a failure
    // of the invocation, not an environment to tolerate the way ordinary
    // suite runs do.
    if (!::OloEngine::Tests::RenderPropertyFixture::IsGpuAvailable())
    {
        FAIL() << "--olo-capture-manifest was given but no usable GL 4.6 context is available — "
                  "a capture invocation cannot succeed headless (run on a GPU box, or use the "
                  "editor front door)";
    }

    // -- Manifest (parsed BEFORE renderer init: the mock clock must be live
    //    when Renderer3D seeds its dt trackers, or the first frame's fog/wind
    //    dt depends on process uptime — a fixed phase offset in every
    //    accumulated history that run-twice comparisons would not see but
    //    cross-invocation-context comparisons would) ------------------------
    const fs::path manifestPath = ResolveManifestPath(opts.CaptureManifestPath);
    ASSERT_FALSE(manifestPath.empty()) << "manifest not found: tried '" << opts.CaptureManifestPath << "' and '"
                                       << (fs::path("..") / opts.CaptureManifestPath).string()
                                       << "' (cwd is OloEditor/ once the GL context is up)";
    std::string parseError;
    const auto manifest = Benchmark::LoadBenchmarkManifest(manifestPath, parseError);
    ASSERT_TRUE(manifest.has_value()) << parseError;

    if (!manifest->SupportsBackend("opengl"))
    {
        GTEST_SKIP() << "manifest '" << manifest->Id.ToView()
                     << "' does not declare the opengl backend; run it through the editor front door";
    }

    // -- Determinism levers, BEFORE the renderer and the scene exist --------
    RandomUtils::SetGlobalSeed(manifest->Seed);
    ScopedMockClock mockClock(manifest->StartTimeSeconds);

    OloEngine::Tests::EnsureProcessRendererInitialized();
    // An explicit A/B lever for #1839/#1895, test-binary-only like the delay
    // above: the same binary with a coat's tier change built inline, as it was
    // before those, so a timing difference is the worker path's alone and not
    // anything else the branch carries. It changes when work runs, never what.
    // Put back however the test exits: the pass outlives it (the process-global
    // leak class RendererAttachedTest guards against).
    struct RestoreWorkerPath
    {
        GroomRenderPass* Pass = nullptr;
        bool Was = true;
        ~RestoreWorkerPath()
        {
            if (Pass != nullptr)
            {
                Pass->SetRestPreparationOnWorker(Was);
            }
        }
    } restoreWorkerPath;
    if (Env::Get("OLO_BENCH_INLINE_GROOM_PREPARATION"))
    {
        if (GroomRenderPass* pass = Renderer3D::GetGroomRenderPass())
        {
            restoreWorkerPath.Pass = pass;
            restoreWorkerPath.Was = pass->IsRestPreparationOnWorker();
            pass->SetRestPreparationOnWorker(false);
            std::printf("[BenchmarkCapture] A/B: a coat's tier change is built inline (worker path off)\n");
        }
    }
    // The editor's Application starts the task scheduler's workers; this host
    // is a test with no Application, alone in its process (a capture tool run
    // filters to it), so nothing else does. Without them every ParallelFor in
    // the frame ran inline -- the groom coat bake's slabs among them -- and
    // the GL host measured a frame the editor never runs (#1589;
    // substituted-seams-compound.md rule 14, RendererAttachedTest::SetUp).
    if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0u)
    {
        LowLevelTasks::FScheduler::Get().StartWorkers();
    }
    std::string presetError;
    ASSERT_TRUE(Benchmark::ValidatePresetAdmission(*manifest, "opengl", presetError)) << presetError;
    {
        auto wrongBackend = *manifest;
        wrongBackend.PresetIdsByBackend["opengl"] = "vk-forward-native";
        EXPECT_FALSE(Benchmark::ValidatePresetAdmission(wrongBackend, "opengl", presetError));
        EXPECT_NE(presetError.find("backend disagrees"), std::string::npos);

        auto missingPath = *manifest;
        missingPath.RendererSettings.Path.reset();
        EXPECT_FALSE(Benchmark::ValidatePresetAdmission(missingPath, "opengl", presetError));
        EXPECT_NE(presetError.find("path disagrees"), std::string::npos);

        // #1502: there is no preset-less capture any more.
        auto noPreset = *manifest;
        noPreset.PresetIdsByBackend.erase("opengl");
        EXPECT_FALSE(Benchmark::ValidatePresetAdmission(noPreset, "opengl", presetError));
        EXPECT_NE(presetError.find("names no renderer-support preset"), std::string::npos);
    }

    // -- Project mount (the REAL SandboxProject — capture reads assets, and
    //    the .scenebin sidecar Deserialize writes next to the scene is
    //    git-ignored) --------------------------------------------------------
    const fs::path projectFile = fs::path("SandboxProject") / "Sandbox.oloproj";
    ASSERT_TRUE(fs::exists(projectFile)) << "expected to run from OloEditor/ (cwd: " << fs::current_path().string()
                                         << ")";
    ASSERT_TRUE(Project::Load(projectFile));
    auto assetManager = Ref<EditorAssetManager>::Create();
    // No file watcher: a capture only reads.
    assetManager->Initialize(/*startFileWatcher=*/false);
    Project::SetAssetManager(assetManager);
    struct AssetManagerShutdown
    {
        Ref<EditorAssetManager> Mgr;
        ~AssetManagerShutdown()
        {
            if (Mgr)
            {
                Mgr->Shutdown();
            }
        }
    } assetManagerShutdown{ assetManager };

    // -- Scene --------------------------------------------------------------
    const fs::path scenePath = Project::GetAssetDirectory() / manifest->ScenePath.ToStdString();
    ASSERT_TRUE(fs::exists(scenePath)) << "manifest Scene not found: " << scenePath.string();
    auto scene = Scene::Create();
    {
        SceneSerializer serializer(scene);
        ASSERT_TRUE(serializer.Deserialize(scenePath)) << "scene failed to deserialize — see the engine log";
    }
    if (scene->GetStreamingSettings().Enabled)
        scene->InitializeEditorStreamer();

    // A benchmark capture is a picture of the SCENE, not of the editor: turn
    // off every editor-only viewport helper the editor render path would
    // otherwise draw into the frame (the infinite grid, the world-axis helper,
    // light gizmos, camera frustums).
    scene->SetGridVisible(false);
    scene->SetWorldAxisHelperVisible(false);
    scene->SetLightGizmosVisible(false);
    scene->SetCameraFrustumsVisible(false);

    // -- Renderer-side settings the scene cannot serialize ------------------
    // Snapshot everything this run overwrites — the manifest-applied structs
    // AND the seven scene-copied blocks — so a user-filtered invocation that
    // runs other GPU tests after this one (`--gtest_filter=*` overrides the
    // capture-mode narrowing) does not leak benchmark-scene fog/wind/snow
    // settings into them. The restore runs in the destructor, so a fatal
    // assertion anywhere below (a foliage rebuild that never published, a
    // result directory that cannot be written) restores them too. Declared
    // after the scene, so it runs while the scene is still alive.
    struct RendererConfigurationRestore
    {
        std::remove_cvref_t<decltype(Renderer3D::GetRendererSettings())> Renderer = Renderer3D::GetRendererSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetShadowMap().GetSettings())> Shadow = Renderer3D::GetShadowMap().GetSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetPostProcessSettings())> PostProcess = Renderer3D::GetPostProcessSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetSnowSettings())> Snow = Renderer3D::GetSnowSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetWindSettings())> Wind = Renderer3D::GetWindSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetSnowAccumulationSettings())> SnowAccumulation = Renderer3D::GetSnowAccumulationSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetSnowEjectaSettings())> SnowEjecta = Renderer3D::GetSnowEjectaSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetSkinDiffusionSettings())> SkinDiffusion = Renderer3D::GetSkinDiffusionSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetPrecipitationSettings())> Precipitation = Renderer3D::GetPrecipitationSettings();
        std::remove_cvref_t<decltype(Renderer3D::GetFogSettings())> Fog = Renderer3D::GetFogSettings();

        RendererConfigurationRestore() = default;
        RendererConfigurationRestore(const RendererConfigurationRestore&) = delete;
        RendererConfigurationRestore& operator=(const RendererConfigurationRestore&) = delete;
        ~RendererConfigurationRestore()
        {
            Renderer3D::GetPostProcessSettings() = PostProcess;
            Renderer3D::GetRendererSettings() = Renderer;
            Renderer3D::GetShadowMap().SetSettings(Shadow);
            Renderer3D::GetSnowSettings() = Snow;
            Renderer3D::GetWindSettings() = Wind;
            Renderer3D::GetSnowAccumulationSettings() = SnowAccumulation;
            Renderer3D::GetSnowEjectaSettings() = SnowEjecta;
            Renderer3D::GetSkinDiffusionSettings() = SkinDiffusion;
            Renderer3D::GetPrecipitationSettings() = Precipitation;
            Renderer3D::GetFogSettings() = Fog;
            Renderer3D::ApplyRendererSettings();
            Renderer3D::SetRenderScale(1.0f);
        }
    } const rendererConfigurationRestore;
    {
        // The editor's scene-open copies the scene's serialized settings
        // blocks into the renderer (EditorLayer's OpenScene finalizer). Plain
        // Deserialize only STORES them on the Scene — without these copies the
        // scene's SSAO/fog/wind flags silently never reach the GPU and their
        // AOVs (AOBuffer, FogColor) have no backing at capture time. Mirror
        // the editor's full set; quality tiering is deliberately NOT applied —
        // the manifest pins quality explicitly.
        Renderer3D::GetPostProcessSettings() = scene->GetPostProcessSettings();
        Renderer3D::GetSnowSettings() = scene->GetSnowSettings();
        Renderer3D::GetWindSettings() = scene->GetWindSettings();
        Renderer3D::GetSnowAccumulationSettings() = scene->GetSnowAccumulationSettings();
        Renderer3D::GetSnowEjectaSettings() = scene->GetSnowEjectaSettings();
        Renderer3D::GetSkinDiffusionSettings() = scene->GetSkinDiffusionSettings();
        Renderer3D::GetPrecipitationSettings() = scene->GetPrecipitationSettings();
        Renderer3D::GetFogSettings() = scene->GetFogSettings();

        // The manifest's renderer-side state, applied ON TOP of the scene's
        // blocks — ONE shared implementation with the editor front door.
        Benchmark::ApplyManifestRendererState(*manifest);
    }

    // -- Enable the full 3D draw path (same recipe as RendererAttachedTest::
    //    EnableRendering: both resizes are required or the graph runs against
    //    unsized framebuffers) ----------------------------------------------
    const u32 width = manifest->Width;
    const u32 height = manifest->Height;
    scene->SetIs3DModeEnabled(true);
    scene->OnViewportResize(width, height);
    Renderer3D::OnWindowResize(width, height);
    scene->SetRenderingEnabled(true);

    // -- Warm + capture, per camera, one monotonic mock clock ---------------
    const f32 dt = manifest->FixedDtSeconds;
    const Timestep ts{ dt };
    const f32 aspect = static_cast<f32>(width) / static_cast<f32>(height);
    u32 frameIndex = 0;
    TArray<Benchmark::CameraCaptureSet> cameraSets;
    Benchmark::MeasurementRecord runInfoMeasurement;
    runInfoMeasurement.DeadlineMs = manifest->MeasurementDeadlineMs;

    for (const auto& cameraSpec : manifest->Cameras)
    {
        EditorCamera camera(cameraSpec.FovDegrees, aspect, cameraSpec.NearClip, cameraSpec.FarClip);
        camera.SetViewportSize(static_cast<f32>(width), static_cast<f32>(height));

        const u32 warmFrames = cameraSpec.WarmupFrames.value_or(manifest->WarmupFrames);
        for (u32 i = 0; i < warmFrames; ++i)
        {
            // Re-pose EVERY frame, not once before the loop. For a still
            // camera CameraPoseAtFrame returns the declared pose and this is
            // the old behaviour exactly; for a `Motion:` camera it is what
            // makes the shot move, so the velocity buffer and the temporal
            // history rejection paths see real movement (issue #1239).
            const auto pose = Benchmark::CameraPoseAtFrame(cameraSpec, i, dt);
            camera.SetPose(pose.Position, glm::radians(pose.YawDegrees), glm::radians(pose.PitchDegrees));

            Time::SetMockTime(manifest->StartTimeSeconds + static_cast<f32>(frameIndex) * dt);
            std::string entityMotionError;
            ASSERT_TRUE(Benchmark::ApplyEntityMotion(*scene, *manifest, frameIndex, entityMotionError)) << entityMotionError;
            {
                GLStateGuard guard("BenchmarkCapture", GLStateGuard::Policy::Restore);
                scene->OnUpdateEditor(ts, camera);
            }
            ++frameIndex;
        }

        // The task workers run on this host (above), so a foliage
        // regeneration a warm frame started publishes asynchronously. Measure
        // only once it has published, or the first measured frames can draw
        // the layers from before it (foliage-regeneration-is-async-once-
        // workers-start.md). The wait drives each renderer's AdvanceRebuild
        // directly, as FoliageCostBaselineTest does, and never ticks the
        // scene: frameIndex, the mock clock and entity motion stay on the
        // manifest's fixed schedule however long publication takes. Bounded
        // like RendererAttachedTest's FinishFoliageRegeneration.
        // AdvanceRebuild cancels a rebuild that throws, which also clears
        // IsRebuilding, so "no longer rebuilding" is not "published": each
        // renderer that was rebuilding must also have advanced its published
        // serial, or the capture would measure the layers from before it.
        struct PendingFoliage
        {
            FoliageRenderer* Renderer = nullptr;
            u64 SerialBefore = 0;
        };
        TArray<PendingFoliage> pendingFoliage;
        for (const auto entity : scene->GetAllEntitiesWith<FoliageComponent>())
        {
            auto& foliage = Entity{ entity, scene.get() }.GetComponent<FoliageComponent>();
            if (foliage.m_Renderer && foliage.m_Renderer->IsRebuilding())
                pendingFoliage.Add({ foliage.m_Renderer.get(), foliage.m_Renderer->GetPublishedRebuildSerial() });
        }
        const auto advanceFoliage = [&pendingFoliage]()
        {
            bool rebuilding = false;
            for (const auto& pending : pendingFoliage)
            {
                if (!pending.Renderer->IsRebuilding())
                    continue;
                GLStateGuard guard("BenchmarkCapture", GLStateGuard::Policy::Restore);
                pending.Renderer->AdvanceRebuild();
                rebuilding = rebuilding || pending.Renderer->IsRebuilding();
            }
            return rebuilding;
        };
        const auto rebuildDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        bool foliageRebuilding = advanceFoliage();
        while (foliageRebuilding && std::chrono::steady_clock::now() < rebuildDeadline)
        {
            std::this_thread::yield();
            foliageRebuilding = advanceFoliage();
        }
        ASSERT_FALSE(foliageRebuilding) << "a foliage regeneration never reached publication within 30 s";
        for (const auto& pending : pendingFoliage)
            ASSERT_GT(pending.Renderer->GetPublishedRebuildSerial(), pending.SerialBefore)
                << "a foliage regeneration ended without publishing (AdvanceRebuild cancelled it); "
                   "the capture would measure the layers from before it";

        for (u32 i = 0; i < manifest->MeasurementFrames; ++i)
        {
            const auto pose = Benchmark::CameraPoseAtFrame(cameraSpec, warmFrames + i, dt);
            camera.SetPose(pose.Position, glm::radians(pose.YawDegrees), glm::radians(pose.PitchDegrees));
            Time::SetMockTime(manifest->StartTimeSeconds + static_cast<f32>(frameIndex) * dt);
            std::string entityMotionError;
            ASSERT_TRUE(Benchmark::ApplyEntityMotion(*scene, *manifest, frameIndex, entityMotionError)) << entityMotionError;
            const u64 groomFrameTickBefore = Benchmark::GroomFrameTick();
            const auto begin = std::chrono::steady_clock::now();
            {
                GLStateGuard guard("BenchmarkMeasurement", GLStateGuard::Policy::Restore);
                scene->OnUpdateEditor(ts, camera);
            }
            if (injectedDelayMs > 0u)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(injectedDelayMs));
            }
            const f64 renderCallMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
            auto sample = Benchmark::SnapshotMeasuredFrame(cameraSpec.Id.ToView(), i, renderCallMs);
            Benchmark::SnapshotSceneStreaming(*scene, sample, groomFrameTickBefore);
            runInfoMeasurement.Frames.Add(std::move(sample));
            ++frameIndex;
        }

        const Benchmark::CaptureContext captureContext{ cameraSpec.NearClip, cameraSpec.FarClip };

        // A frame sequence (#1259) continues the camera's and the scene's motion
        // past the measured frames, reading back its attachments every step.
        TArray<Benchmark::CameraSequenceFrame> sequenceFrames;
        if (cameraSpec.HasSequence())
        {
            u32 frameInCamera = warmFrames + manifest->MeasurementFrames;
            for (u32 step = 0; step < cameraSpec.Sequence.Count; ++step)
            {
                for (u32 f = 0; f < cameraSpec.Sequence.Every; ++f)
                {
                    const auto pose = Benchmark::CameraPoseAtFrame(cameraSpec, frameInCamera, dt);
                    camera.SetPose(pose.Position, glm::radians(pose.YawDegrees), glm::radians(pose.PitchDegrees));
                    Time::SetMockTime(manifest->StartTimeSeconds + static_cast<f32>(frameIndex) * dt);
                    std::string entityMotionError;
                    ASSERT_TRUE(Benchmark::ApplyEntityMotion(*scene, *manifest, frameIndex, entityMotionError))
                        << entityMotionError;
                    {
                        GLStateGuard guard("BenchmarkSequence", GLStateGuard::Policy::Restore);
                        scene->OnUpdateEditor(ts, camera);
                    }
                    ++frameIndex;
                    ++frameInCamera;
                }
                Benchmark::CameraSequenceFrame sequenceFrame;
                sequenceFrame.Step = step;
                sequenceFrame.FrameInCamera = frameInCamera - 1u;
                sequenceFrame.CaptureFrameIndex = frameIndex;
                sequenceFrame.MockTimeSeconds = manifest->StartTimeSeconds + static_cast<f32>(frameIndex - 1u) * dt;
                sequenceFrame.Attachments =
                    Benchmark::CaptureSequenceAttachments(*manifest, cameraSpec.Sequence, "opengl", captureContext);
                for (const auto& attachment : sequenceFrame.Attachments)
                {
                    EXPECT_TRUE(attachment.Error.IsEmpty())
                        << "camera '" << cameraSpec.Id.ToView() << "' sequence step " << step << " attachment '"
                        << attachment.Spec.Name.ToView() << "': " << attachment.Error.ToView();
                }
                sequenceFrames.Add(std::move(sequenceFrame));
            }
        }

        auto set = Benchmark::CaptureCameraSet(*manifest, cameraSpec.Id.ToView(), frameIndex, "opengl", captureContext);
        set.Sequence = std::move(sequenceFrames);
        for (const auto& attachment : set.Attachments)
        {
            EXPECT_TRUE(attachment.Error.IsEmpty()) << "camera '" << cameraSpec.Id.ToView() << "' attachment '"
                                                    << attachment.Spec.Name.ToView() << "': " << attachment.Error.ToView();
        }
        cameraSets.Add(std::move(set));
    }

    // -- Provenance + result directory --------------------------------------
    Benchmark::RunInfo runInfo;
    runInfo.Backend = "opengl";
    if (const auto* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR)))
    {
        runInfo.GpuVendor = vendor;
    }
    if (const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER)))
    {
        runInfo.GpuRenderer = renderer;
    }
    runInfo.CommitSha = Benchmark::QueryCommitShaViaGit();
    runInfo.MachineTag = Benchmark::ResolveMachineTag(opts.PerfMachine);
    runInfo.Host = "test-binary";
    runInfo.TotalFramesRendered = frameIndex;
    // The clock value the LAST RENDERED frame actually saw — the loop sets
    // the mock BEFORE incrementing frameIndex, so it is (frameIndex - 1) * dt.
    // Anyone reconstructing the captured frame's animation phase needs this
    // exact value, not one tick ahead of it. (The schema guarantees at least
    // one warm frame, so frameIndex >= 1 here.)
    runInfo.FinalMockTimeSeconds = manifest->StartTimeSeconds + static_cast<f32>(frameIndex - 1) * dt;
    runInfo.PassTimings = Benchmark::SnapshotPassTimings();
    runInfo.Timing = Benchmark::SnapshotTimingValidity();
    runInfo.Resolution = Benchmark::SnapshotResolution();
    runInfo.Counters = Benchmark::SnapshotRendererCounters();
    runInfo.MemoryReport = RendererMemoryTracker::GetInstance().BuildReport();
    runInfo.Configuration = Benchmark::SnapshotAppliedConfiguration();
    runInfo.Measurement = std::move(runInfoMeasurement);
    // Keep the renderer and asset manager alive: this isolates the cost of
    // releasing the scene while exposing caches and pools that remain live.
    runInfo.Crowd = scene->ReadCrowdVisibilityCounts();
    scene = nullptr;
    runInfo.GpuResidentBytesAfterSceneRelease = RendererMemoryTracker::GetInstance().GetGpuResidentBytes();

    const fs::path outDir = !opts.CaptureOutDir.empty()
                                ? fs::path(opts.CaptureOutDir)
                                : fs::path("assets") / "benchmark" / "captures" / manifest->Id.ToStdString();
    std::string writeError;
    ASSERT_TRUE(Benchmark::WriteResultDirectory(*manifest, manifestPath, outDir, std::span{ cameraSets.GetData(), static_cast<sizet>(cameraSets.Num()) }, runInfo, writeError))
        << writeError;
    {
        std::ofstream calibration(outDir / "calibration.json");
        calibration << "{\"injectedWallDelayMs\":" << injectedDelayMs
                    << ",\"channel\":\"renderCallMs\",\"scope\":\"test-binary negative control only\"}\n";
        calibration.close();
        ASSERT_TRUE(calibration) << "cannot persist capture calibration provenance";
    }

    // The renderer configuration is restored when rendererConfigurationRestore
    // leaves scope, after this log line.
    OLO_CORE_INFO("[BenchmarkCapture] '{}' captured {} camera(s) over {} frame(s) into '{}'", manifest->Id.ToView(),
                  cameraSets.Num(), frameIndex, outDir.string());
}
