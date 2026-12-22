// OLO_TEST_LAYER: integration
//
// olo_benchmark_capture on an editor whose window is minimized part-way (#1871).
//
// A minimized editor renders no frames but still answers every marshalled read.
// The capture used to wait 120 s for the frame that never came, record a
// timeout and go on to the next camera, which waited twice more: 10 to 14
// minutes of silence that read as a hung renderer. It must stop within seconds,
// name the window and the camera, write nothing, and put the session back. A
// cancelled capture puts it back too, though it may not marshal any more.
//
// The golden case is the other half: olo_render_compare_golden must not write
// the frame a minimized editor last drew as the new golden.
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

#include <glm/glm.hpp>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <vector>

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
            // Every size the viewport override took: the user's, the manifest's
            // and what the capture left behind.
            std::vector<glm::uvec2> ViewportSizes;
            glm::vec3 CameraBefore{ 0.0f };
            glm::vec3 CameraAfter{ 0.0f };
            bool GridAfter = false;
        };

        static constexpr glm::uvec2 kUserOverride{ 640u, 360u };

        static void ExpectSessionRestored(const Outcome& outcome)
        {
            const std::vector<glm::uvec2> expected{ kUserOverride, { kWidth, kHeight }, kUserOverride };
            EXPECT_EQ(outcome.ViewportSizes, expected) << "the viewport override the user had set was not put back";
            EXPECT_LT(glm::length(outcome.CameraAfter - outcome.CameraBefore), 1e-3f)
                << "the camera was left at the manifest's pose";
            EXPECT_TRUE(outcome.GridAfter);
        }

        // Runs the capture with the window minimized for the pumps between
        // `minimizeAtFrame` and the moment `minimizedFor` has passed. The client
        // cancels the call once `cancelAtFrame` frames of the scene have rendered.
        Outcome Capture(u64 minimizeAtFrame, std::chrono::milliseconds minimizedFor, u64 cancelAtFrame = 0)
        {
            using Clock = std::chrono::steady_clock;
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            Renderer3D::GetRendererSettings().ShowGrid = true;
            RunEditorFrames(camera, 2);

            Outcome outcome;
            McpHeadlessHost* running = nullptr;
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
                        ++framesSinceOpen;
                    if (cancelAtFrame != 0 && framesSinceOpen == cancelAtFrame)
                        (void)running->Server().HandleMessage(Json{ { "jsonrpc", "2.0" },
                                                                    { "method", "notifications/cancelled" },
                                                                    { "params", { { "requestId", "capture" } } } }); },
                .SetViewportSize = [&outcome](u32 width, u32 height)
                { outcome.ViewportSizes.emplace_back(width, height); },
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
            running = &host;
            EXPECT_NE(host.Start(), 0) << "no port for the MCP server; marshalled reads need it running";
            host.Server().SetWriteConsentMode(MCP::WriteConsentMode::AllowSession);

            const std::filesystem::path dir = TempDir();
            const std::filesystem::path manifest = dir / "parked.yaml";
            std::ofstream(manifest, std::ios::binary) << kManifest;
            const std::filesystem::path outDir = dir / "result";

            (void)host.CallTool("olo_viewport_set_size", Json{ { "width", kUserOverride.x }, { "height", kUserOverride.y } });
            outcome.CameraBefore = camera.GetPosition();

            const auto start = Clock::now();
            outcome.Response = host.CallRaw(
                Json{ { "jsonrpc", "2.0" },
                      { "id", "capture" },
                      { "method", "tools/call" },
                      { "params", { { "name", "olo_benchmark_capture" }, { "arguments", { { "manifest", manifest.string() }, { "outDir", outDir.string() } } } } } },
                std::chrono::minutes(12));
            outcome.Seconds = std::chrono::duration<f64>(Clock::now() - start).count();
            outcome.ResultWritten = std::filesystem::exists(outDir / "result.json");
            host.PumpOnce(); // a cancelled call's cleanup runs from the game-thread queue
            outcome.CameraAfter = camera.GetPosition();
            outcome.GridAfter = Renderer3D::GetRendererSettings().ShowGrid;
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
        ExpectSessionRestored(outcome);
    }

    TEST_F(McpBenchmarkCaptureParkedTest, ACancelledCapturePutsTheEditorSessionBack)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        const Outcome outcome = Capture(std::numeric_limits<u64>::max(), std::chrono::milliseconds(0), 6);

        ASSERT_TRUE(outcome.Response.contains("error")) << outcome.Response.dump(2);
        EXPECT_EQ(outcome.Response["error"].value("code", 0), MCP::kRequestCancelledCode);
        EXPECT_FALSE(outcome.ResultWritten);
        ExpectSessionRestored(outcome);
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
        ExpectSessionRestored(outcome);
    }

    // The host reads the composite back with GL calls, so this one has no Vulkan twin.
    class McpStaleGoldenVisualTest : public RendererAttachedTest
    {
      protected:
        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Entity light = GetScene().CreateEntity("Sun");
            light.AddComponent<DirectionalLightComponent>().m_Intensity = 3.0f;
        }
    };

    TEST_F(McpStaleGoldenVisualTest, AMinimizedEditorNeverRebasesAGolden)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        using Clock = std::chrono::steady_clock;

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        Clock::time_point minimizedUntil{};
        McpHeadlessHost host(McpHeadlessHost::Hooks{
            .GetScene = [this]() -> Ref<Scene>
            { return GetSceneRef(); },
            .GetCompositeFramebuffer = []() -> Ref<Framebuffer>
            { return Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite); },
            .Camera = &camera,
            .RenderWidth = kWidth,
            .RenderHeight = kHeight,
            .RenderOneFrame = [&]()
            { RunEditorFrames(camera, 1); },
            .Iconified = [&minimizedUntil]()
            { return Clock::now() < minimizedUntil; },
        });
        ASSERT_NE(host.Start(), 0);
        host.Server().SetWriteConsentMode(MCP::WriteConsentMode::AllowSession);
        host.PumpOnce();
        host.PumpOnce();

        const std::filesystem::path golden = std::filesystem::path("assets/tests/visual") / "McpStaleGoldenProbe.png";
        std::filesystem::create_directories(golden.parent_path());
        const std::string sentinel = "the golden that must survive";
        std::ofstream(golden, std::ios::binary) << sentinel;
        const auto readGolden = [&golden]()
        {
            std::ifstream in(golden, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const Json posed{ { "goldenPath", golden.filename().string() },
                          { "rebase", true },
                          { "camera", { { "position", { 0.0, 1.0, 6.0 } }, { "yaw", 0.0 }, { "pitch", 0.0 } } } };
        const Json unposed{ { "goldenPath", golden.filename().string() }, { "rebase", true } };

        for (const Json* arguments : { &posed, &unposed })
        {
            minimizedUntil = Clock::now() + std::chrono::hours(1);
            const Json response = host.CallTool("olo_render_compare_golden", *arguments);
            ASSERT_TRUE(response.contains("result")) << response.dump(2);
            const std::string text = response["result"].dump();
            EXPECT_TRUE(response["result"].value("isError", false)) << text;
            EXPECT_NE(text.find("MINIMIZED"), std::string::npos) << text;
            EXPECT_EQ(readGolden(), sentinel) << "a stale frame replaced the golden";
        }

        // Restored after 3 s, inside the 5 s wait: the requested pose renders and
        // becomes the golden.
        minimizedUntil = Clock::now() + std::chrono::seconds(3);
        const Json response = host.CallTool("olo_render_compare_golden", posed);
        ASSERT_TRUE(response.contains("result")) << response.dump(2);
        EXPECT_FALSE(response["result"].value("isError", false)) << response["result"].dump(2);
        EXPECT_EQ(readGolden().substr(1, 3), "PNG");

        std::error_code ec;
        std::filesystem::remove(golden, ec);
    }
} // namespace OloEngine::Tests
