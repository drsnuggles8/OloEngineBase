// OLO_TEST_LAYER: integration
//
// olo_benchmark_capture on an editor whose window is minimized part-way (#1871).
//
// A minimized editor renders no frames but still answers every marshalled read.
// The capture used to wait 120 s for the frame that never came, record a
// timeout and go on to the next camera, which waited twice more: 10 to 14
// minutes of silence that read as a hung renderer. It must stop within seconds,
// name the window and the camera, write nothing, and put the session back.
//
// The real handler runs; McpHeadlessHost parks the way Application::Run does.

#include "OloEnginePCH.h"

#include "McpHeadlessHost.h"
#include "RenderPropertyTest.h"
#include "RendererAttachedTest.h"
#include "TestTempDir.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        using Json = OloEngine::MCP::Json;

        constexpr u32 kWidth = 320;
        constexpr u32 kHeight = 180;

        // Two cameras: the second is what the old capture went on to wait for.
        constexpr const char* kManifest = R"(ManifestVersion: 2
Id: parked-editor-probe
Product: diagnostic
Scene: Scenes/Benchmark/Parked.olo
Backends:
  Supported: [opengl, vulkan]
  Features:
    vulkan:
      UnsupportedAttachments: []
Cameras:
  - Id: first
    Position: [0.0, 1.2, 4.5]
    YawDegrees: 0.0
    PitchDegrees: 10.0
    FovDegrees: 45.0
    Near: 0.1
    Far: 1000.0
  - Id: second
    Position: [1.0, 1.2, 4.5]
    YawDegrees: 0.0
    PitchDegrees: 10.0
    FovDegrees: 45.0
    Near: 0.1
    Far: 1000.0
Output:
  Resolution: [320, 180]
  RenderScale: 1.0
RendererSettings:
  Path: Forward
  RayTracedShadowsEnabled: false
Exposure:
  Mode: Manual
  Exposure: 1.0
Determinism:
  Seed: 1
  StartTimeSeconds: 0.0
  FixedDtSeconds: 0.016666666
Warmup:
  Frames: 4
Measurement:
  Frames: 100
  DeadlineMs: 16.667
Attachments:
  - Name: Beauty
    Source: UIComposite
    Format: png
Tolerance:
  RepeatRmse: 0.0
Presets:
  opengl: gl-forward-native
  vulkan: vk-forward-native
Assets:
  - Path: generated-in-the-test
    Origin: no asset; the scene is built by the test
    License: repository license (no third-party rights)
    Redistribution: committed
    LicenseVerified: in-repo-file
    Version: generated
    Sha256: 0000000000000000000000000000000000000000000000000000000000000000
    Units: metres
    UpAxis: +Y
    ColorSpace: n/a
    Acquisition: built by McpBenchmarkCaptureParkedTest
)";
    } // namespace

    class McpBenchmarkCaptureParkedTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Entity light = GetScene().CreateEntity("Sun");
            light.AddComponent<DirectionalLightComponent>().m_Intensity = 3.0f;
        }

        struct Outcome
        {
            Json Response;
            f64 Seconds = 0.0;
            bool ResultWritten = false;
        };

        // Runs the capture with the window minimized for the pumps between
        // `minimizeAtFrame` and the moment `minimizedFor` has passed.
        Outcome Capture(u64 minimizeAtFrame, std::chrono::milliseconds minimizedFor)
        {
            using Clock = std::chrono::steady_clock;
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            RunEditorFrames(camera, 2);

            u64 framesSinceOpen = 0;
            bool opened = false;
            std::optional<Clock::time_point> minimizedAt;
            McpHeadlessHost host(McpHeadlessHost::Hooks{
                .GetScene = [this]() -> Ref<Scene>
                { return GetSceneRef(); },
                .GetCompositeFramebuffer = []() -> Ref<Framebuffer>
                { return Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite); },
                .Camera = &camera,
                .RenderWidth = kWidth,
                .RenderHeight = kHeight,
                .RenderOneFrame = [&]()
                {
                    RunEditorFrames(camera, 1);
                    if (opened)
                        ++framesSinceOpen; },
                .OpenScene = [&opened](const std::string&)
                { opened = true; },
                .Iconified = [&]()
                {
                    if (framesSinceOpen < minimizeAtFrame)
                        return false;
                    if (!minimizedAt)
                        minimizedAt = Clock::now();
                    return Clock::now() - *minimizedAt < minimizedFor; },
            });
            EXPECT_NE(host.Start(), 0) << "no port for the MCP server; marshalled reads need it running";
            host.Server().SetWriteConsentMode(MCP::WriteConsentMode::AllowSession);

            const std::filesystem::path dir = TempDir();
            const std::filesystem::path manifest = dir / "parked.yaml";
            std::ofstream(manifest, std::ios::binary) << kManifest;
            const std::filesystem::path outDir = dir / "result";

            Outcome outcome;
            const auto start = Clock::now();
            outcome.Response = host.CallTool("olo_benchmark_capture",
                                             Json{ { "manifest", manifest.string() }, { "outDir", outDir.string() } },
                                             std::chrono::minutes(12));
            outcome.Seconds = std::chrono::duration<f64>(Clock::now() - start).count();
            outcome.ResultWritten = std::filesystem::exists(outDir / "result.json");
            return outcome;
        }
    };

    TEST_F(McpBenchmarkCaptureParkedTest, AMinimizedEditorStopsTheCaptureByName)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        const f32 priorScale = Renderer3D::GetRenderScale();
        const auto priorPath = Renderer3D::GetRendererSettings().Path;
        // Early in the first camera. The old capture took 480 s here: two
        // 120 s waits in each of the two cameras.
        const Outcome outcome = Capture(6, std::chrono::hours(1));
        RecordProperty("seconds", std::to_string(outcome.Seconds));

        ASSERT_TRUE(outcome.Response.contains("result")) << outcome.Response.dump(2);
        const std::string text = outcome.Response["result"].dump();
        EXPECT_TRUE(outcome.Response["result"].value("isError", false)) << text;
        EXPECT_NE(text.find("minimized"), std::string::npos) << text;
        EXPECT_NE(text.find("first"), std::string::npos) << "the message names the camera: " << text;
        EXPECT_LT(outcome.Seconds, 30.0) << "waited out a frame deadline no frame could meet";
        EXPECT_FALSE(outcome.ResultWritten);
        EXPECT_EQ(Renderer3D::GetRendererSettings().Path, priorPath);
        EXPECT_FLOAT_EQ(Renderer3D::GetRenderScale(), priorScale);
    }

    TEST_F(McpBenchmarkCaptureParkedTest, AWindowRestoredWithinTheGraceStillCaptures)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        const Outcome outcome = Capture(6, std::chrono::milliseconds(300));

        ASSERT_TRUE(outcome.Response.contains("result")) << outcome.Response.dump(2);
        const Json& result = outcome.Response["result"];
        ASSERT_FALSE(result.value("isError", false)) << result.dump(2);
        const Json& summary = result.at("structuredContent");
        EXPECT_FALSE(summary.value("warmupTimedOut", true));
        EXPECT_EQ(summary.at("cameras").size(), 2u);
        EXPECT_TRUE(outcome.ResultWritten);
    }
} // namespace OloEngine::Tests
