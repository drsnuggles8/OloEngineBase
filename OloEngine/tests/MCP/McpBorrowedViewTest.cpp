// OLO_TEST_LAYER: unit
//
// The capture tools borrow the user's editor: they move its camera, and the
// benchmark capture also pins its viewport size. Two promises, both checked
// through the REAL handlers on a real McpServer whose editor is a fake:
//
//   * the view comes back however the call ends. A cancelled call may not marshal
//     any more, so a restore written as a plain MarshalRead silently never ran;
//   * olo_render_compare_golden writes a golden only from a frame that shows the
//     requested view. The fake's "PNG" names the pose the last frame drew, so a
//     stale frame is visible in the file.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "MCP/BenchmarkCaptureCleanup.h"
#include "MCP/McpEditorViewSnapshot.h"
#include "MCP/McpServer.h"
#include "MCP/McpTools.h"
#include "OloEngine/Task/NamedThreads.h"
#include "TestTempDir.h"

#include <glm/glm.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using OloEngine::MCP::EditorMcpContext;
    using OloEngine::MCP::McpCameraPose;
    using OloEngine::MCP::McpEditorLiveness;
    using OloEngine::MCP::McpEditorViewSnapshot;
    using OloEngine::MCP::McpRenderedView;
    using OloEngine::MCP::McpServer;
    using OloEngine::Tasks::ENamedThread;
    using OloEngine::Tasks::FNamedThreadManager;
    using Json = OloEngine::MCP::Json;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    constexpr f32 kUserYaw = 0.25f;
    constexpr glm::uvec2 kUserOverride{ 1280u, 720u };

    // Every member is touched on the game thread, which is the test's thread.
    struct FakeEditor
    {
        f32 Yaw = kUserYaw;
        glm::uvec2 Override = kUserOverride;
        int Calls = 0;

        u64 Frame = 100;
        f32 RenderedYaw = kUserYaw;
        McpRenderedView View; // what the last rendered frame drew
        u64 Rendered = 0;
        u64 FrameAtRequest = 0; // when a tool first asked what the last frame drew
        u64 RenderedAtRequest = 0;
        u64 RenderedAtCapture = 0;
        std::function<bool()> Iconified = []
        { return false; };
        std::function<bool()> Stalled = []
        { return false; };
        // An update that draws nothing: the frame index moves, the picture does not.
        std::function<bool()> Throttled = []
        { return false; };
        // The target turns unready between the wait and the readback until the
        // wait has answered this many times.
        int ReadyPolls = 0;
        int UnreadyUntilPoll = 0;
        int ViewReads = 0; // times a tool asked what the last frame drew: once with its request, then per readback

        void Tick()
        {
            if (Iconified() || Stalled())
                return;
            ++Frame;
            if (Throttled())
                return;
            ++Rendered;
            OloEngine::MCP::NoteRenderedView(View, Shown(Yaw));
            RenderedYaw = Yaw;
        }

        [[nodiscard]] static McpRenderedView Shown(f32 yaw)
        {
            McpRenderedView view;
            view.EditorCamera = true;
            view.Pose.YawRadians = yaw;
            return view;
        }

        // Stops the frames `frames` after the request until the tool has looked at what
        // the last one drew, so its first readback finds exactly this frame.
        void HoldForTheFirstReadback(u64 frames)
        {
            Stalled = [this, frames]
            { return ViewReads == 1 && Frame >= FrameAtRequest + frames; };
        }

        [[nodiscard]] bool TargetUnready() const
        {
            return ReadyPolls < UnreadyUntilPoll;
        }

        [[nodiscard]] static std::string Png(f32 yaw)
        {
            return "frame drawn at yaw " + std::to_string(yaw);
        }

        [[nodiscard]] EditorMcpContext Context()
        {
            EditorMcpContext context;
            context.GetActiveScene = [this]() -> OloEngine::Ref<OloEngine::Scene>
            {
                ++Calls;
                return nullptr;
            };
            context.GetCameraPose = [this]
            {
                McpCameraPose pose;
                pose.YawRadians = Yaw;
                return pose;
            };
            context.SetCameraPose = [this](const glm::vec3&, f32 yaw, f32, f32, OloEngine::MCP::CameraPoseTransition)
            {
                Yaw = yaw;
                View.HistoryCut = true;
            };
            context.OrbitCamera = [this](const glm::vec3&, f32 yaw, f32, f32)
            { Yaw = yaw; };
            context.RestoreCameraPose = [this](const McpCameraPose& pose)
            {
                Yaw = pose.YawRadians;
                ++Calls;
            };
            context.GetViewportSizeOverride = [this]
            { return Override; };
            context.SetViewportSizeOverride = [this](u32 width, u32 height)
            {
                Override = { width, height };
                ++Calls;
            };
            context.GetRenderedView = [this]
            {
                if (++ViewReads == 1)
                {
                    FrameAtRequest = Frame;
                    RenderedAtRequest = Rendered;
                }
                return View;
            };
            context.GetFrameIndex = [this]() -> u64
            { return Frame; };
            context.IsCaptureUnready = [this]
            {
                ++ReadyPolls;
                return false;
            };
            context.GetEditorLiveness = [this]
            {
                McpEditorLiveness liveness;
                liveness.Available = true;
                liveness.FrameIndex = Frame;
                liveness.Iconified = Iconified();
                liveness.CaptureUnready = TargetUnready();
                return liveness;
            };
            context.CaptureViewportPng = [this](int, OloEngine::MCP::McpCaptureRegion)
            {
                RenderedAtCapture = Rendered;
                const std::string png = TargetUnready() ? "unready target" : Png(RenderedYaw);
                return std::vector<u8>(png.begin(), png.end());
            };
            return context;
        }
    };

    struct ScopedWorkingDirectory
    {
        explicit ScopedWorkingDirectory(const std::filesystem::path& to)
            : Previous(std::filesystem::current_path())
        {
            std::filesystem::current_path(to);
        }
        ~ScopedWorkingDirectory()
        {
            std::error_code ec;
            std::filesystem::current_path(Previous, ec);
        }
        ScopedWorkingDirectory(const ScopedWorkingDirectory&) = delete;
        auto operator=(const ScopedWorkingDirectory&) -> ScopedWorkingDirectory& = delete;

        std::filesystem::path Previous;
    };

    class McpBorrowedView : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            auto& manager = FNamedThreadManager::Get();
            m_AttachedGameThread = manager.GetCurrentThreadIfKnown() != ENamedThread::GameThread;
            if (m_AttachedGameThread)
                manager.AttachToThread(ENamedThread::GameThread);
            DrainQueue();
            OloEngine::MCP::RegisterBuiltinTools(m_Server);
            m_Server.SetWriteConsentMode(OloEngine::MCP::WriteConsentMode::AllowSession);
            ASSERT_TRUE(StartOnAFreePort(m_Server));
        }

        [[nodiscard]] static bool StartOnAFreePort(McpServer& server)
        {
            // A process-varying base, striding past Windows' excluded port blocks.
            static int anchor = 0;
            const auto base = static_cast<u32>(reinterpret_cast<std::uintptr_t>(&anchor) % 40000u);
            bool started = false;
            for (u32 attempt = 0; attempt < 40 && !started; ++attempt)
                started = server.Start(static_cast<u16>(20000u + (base + attempt * 769u) % 40000u));
            return started;
        }

        void TearDown() override
        {
            m_Server.Stop();
            DrainQueue();
            if (m_AttachedGameThread)
                FNamedThreadManager::Get().DetachFromThread(ENamedThread::GameThread);
        }

        static void DrainQueue()
        {
            FNamedThreadManager::Get().GetQueue(ENamedThread::GameThread).ProcessAll(true);
        }

        // Runs the tool on a worker and this thread's frame loop beside it.
        // `perFrame` sees the editor after each drain.
        Json Call(const std::string& tool, const Json& arguments, const std::function<void()>& perFrame = {}, McpServer* server = nullptr)
        {
            auto result = std::async(std::launch::async, [server = server ? server : &m_Server, tool, arguments]
                                     { return server->HandleMessage(Json{ { "jsonrpc", "2.0" },
                                                                          { "id", "borrow" },
                                                                          { "method", "tools/call" },
                                                                          { "params", { { "name", tool }, { "arguments", arguments } } } }); });
            while (result.wait_for(1ms) != std::future_status::ready)
            {
                m_Editor.Tick();
                DrainQueue();
                if (perFrame)
                    perFrame();
            }
            return result.get();
        }

        void Cancel()
        {
            Cancel(m_Server);
        }

        static void Cancel(McpServer& server)
        {
            (void)server.HandleMessage(Json{ { "jsonrpc", "2.0" },
                                             { "method", "notifications/cancelled" },
                                             { "params", { { "requestId", "borrow" } } } });
        }

        static Json Pose()
        {
            return Json{ { "position", { 0.0, 1.0, 6.0 } }, { "yaw", 90.0 }, { "pitch", 0.0 } };
        }

        FakeEditor m_Editor;
        McpServer m_Server{ m_Editor.Context() };
        bool m_AttachedGameThread = false;
    };

    // The golden the tool may or may not write, in a directory of this test's own.
    class McpStaleGolden : public McpBorrowedView
    {
      protected:
        static constexpr const char* kSentinel = "the golden that must survive";

        void SetUp() override
        {
            McpBorrowedView::SetUp();
            const auto dir = OloEngine::Tests::TempDir();
            std::filesystem::create_directories(dir / "assets/tests/visual");
            m_Golden = dir / "assets/tests/visual/probe.png";
            std::ofstream(m_Golden, std::ios::binary) << kSentinel;
            m_Cwd.emplace(dir);
        }

        void TearDown() override
        {
            m_Cwd.reset();
            McpBorrowedView::TearDown();
        }

        [[nodiscard]] std::string Golden() const
        {
            std::ifstream in(m_Golden, std::ios::binary);
            return { std::istreambuf_iterator<char>(in), {} };
        }

        void ExpectRefused(const Json& response) const
        {
            ASSERT_TRUE(response.contains("result")) << response.dump(2);
            EXPECT_TRUE(response["result"].value("isError", false)) << response["result"].dump(2);
            EXPECT_NE(response["result"].dump().find("stale frame"), std::string::npos) << response["result"].dump(2);
            EXPECT_EQ(Golden(), kSentinel) << "a stale frame replaced the golden";
        }

        void ExpectWritten(const Json& response, f32 yaw) const
        {
            ASSERT_TRUE(response.contains("result")) << response.dump(2);
            EXPECT_FALSE(response["result"].value("isError", false)) << response["result"].dump(2);
            EXPECT_EQ(Golden(), FakeEditor::Png(yaw));
        }

        std::filesystem::path m_Golden;
        std::optional<ScopedWorkingDirectory> m_Cwd;
    };
} // namespace

TEST_F(McpBorrowedView, ACancelledCaptureToolPutsTheCameraBack)
{
    const ScopedWorkingDirectory cwd(OloEngine::Tests::TempDir());
    for (const std::string tool : { "olo_screenshot", "olo_render_compare_golden" })
    {
        SCOPED_TRACE(tool);
        m_Editor.Yaw = kUserYaw;
        // No frame completes, so the tool sits in its wait with the camera moved.
        m_Editor.Stalled = []
        { return true; };
        bool moved = false;
        Json arguments{ { "camera", Pose() } };
        if (tool == "olo_render_compare_golden")
            arguments["goldenPath"] = "probe.png";
        const Json response = Call(tool, arguments, [this, &moved]
                                   {
            if (!moved && m_Editor.Yaw > 1.0f)
            {
                moved = true;
                Cancel();
            } });
        DrainQueue();

        EXPECT_TRUE(moved) << "the camera was never borrowed: " << response.dump(2);
        ASSERT_TRUE(response.contains("error")) << response.dump(2);
        EXPECT_EQ(response["error"].value("code", 0), OloEngine::MCP::kRequestCancelledCode);
        EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw) << "the user's camera was left at the capture's pose";
    }
}

// The benchmark capture's cleanup route, with a marshal that refuses as it does
// for a cancelled call. The override the user had set comes back, not a cleared one.
TEST_F(McpBorrowedView, AQueuedCleanupPutsTheCameraAndTheViewportOverrideBack)
{
    OloEngine::MCP::Detail::BenchmarkCaptureAdmission admission;
    const auto snapshot = McpEditorViewSnapshot::Take(m_Server.Context());
    m_Editor.Yaw = 2.0f;
    m_Editor.Override = { 1920u, 1080u };
    OloEngine::MCP::Detail::DispatchBenchmarkCleanup(admission, [snapshot]
                                                     { snapshot.Restore(); }, [](const auto&)
                                                     { throw std::runtime_error("request cancelled"); }, [](auto work)
                                                     { OloEngine::Tasks::EnqueueGameThreadTask(std::move(work), "EditorViewRestoreTest"); });
    EXPECT_FLOAT_EQ(m_Editor.Yaw, 2.0f);
    DrainQueue();
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
    EXPECT_EQ(m_Editor.Override, kUserOverride);
    EXPECT_FALSE(admission.CleanupFailed());
}

// Another command moves the camera and sizes the viewport while a benchmark capture
// holds both, and is told it succeeded. The capture's cleanup must not undo that,
// also when the capture has moved the camera again since.
TEST_F(McpBorrowedView, ARequestMadeWhileTheViewIsBorrowedIsWhatComesBack)
{
    const auto borrowed = McpEditorViewSnapshot::Take(m_Server.Context());
    m_Editor.Yaw = 2.0f;
    m_Editor.Override = { 1920u, 1080u };
    ASSERT_FALSE(Call("olo_camera_set_pose", Pose())["result"].value("isError", false));
    ASSERT_FALSE(Call("olo_viewport_set_size", { { "width", 640 }, { "height", 360 } })["result"].value("isError", false));
    m_Editor.Yaw = 3.0f;
    borrowed.Restore();
    EXPECT_FLOAT_EQ(m_Editor.Yaw, glm::radians(90.0f));
    EXPECT_EQ(m_Editor.Override, glm::uvec2(640u, 360u));

    // Clearing the override is a request too. The camera request above is older than
    // this borrow, so it does not come back.
    m_Editor.Yaw = kUserYaw;
    const auto again = McpEditorViewSnapshot::Take(m_Server.Context());
    m_Editor.Override = { 1920u, 1080u };
    ASSERT_FALSE(Call("olo_viewport_set_size", { { "reset", true } })["result"].value("isError", false));
    m_Editor.Yaw = 2.0f;
    again.Restore();
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
    EXPECT_EQ(m_Editor.Override, glm::uvec2(0u, 0u));
}

// A tool that borrows the camera itself asks for nothing to be kept.
TEST_F(McpBorrowedView, AScreenshotDuringACaptureIsNotARequest)
{
    const auto borrowed = McpEditorViewSnapshot::Take(m_Server.Context());
    m_Editor.Yaw = 2.0f;
    ASSERT_FALSE(Call("olo_screenshot", { { "camera", Pose() } })["result"].value("isError", false));
    EXPECT_FLOAT_EQ(m_Editor.Yaw, 2.0f);
    borrowed.Restore();
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

// A capture and a screenshot overlap and the capture ends first. Restoring what each
// one found would leave the user at the capture's pose.
TEST_F(McpBorrowedView, OverlappingBorrowsEndingInAnyOrderBringTheUsersViewBack)
{
    for (const bool requested : { false, true })
    {
        for (const bool outerFirst : { false, true })
        {
            SCOPED_TRACE(testing::Message() << "requested " << requested << ", outer first " << outerFirst);
            m_Editor.Yaw = kUserYaw;
            const auto outer = McpEditorViewSnapshot::Take(m_Server.Context());
            if (requested)
            {
                ASSERT_FALSE(Call("olo_camera_set_pose", Pose())["result"].value("isError", false));
            }
            m_Editor.Yaw = 2.0f;
            const auto inner = McpEditorViewSnapshot::TakeCamera(m_Server.Context());
            m_Editor.Yaw = 3.0f;

            (outerFirst ? outer : inner).Restore();
            EXPECT_FLOAT_EQ(m_Editor.Yaw, outerFirst ? 3.0f : 2.0f) << "the view the other one still holds";
            (outerFirst ? inner : outer).Restore();
            EXPECT_FLOAT_EQ(m_Editor.Yaw, requested ? glm::radians(90.0f) : kUserYaw);
        }
    }
}

// A tool that unwound without letting go must not swallow the next request.
TEST_F(McpBorrowedView, ABorrowNobodyHoldsAnyMoreTakesNoRequest)
{
    (void)McpEditorViewSnapshot::Take(m_Server.Context());
    const auto held = McpEditorViewSnapshot::Take(m_Server.Context());
    ASSERT_FALSE(Call("olo_camera_set_pose", Pose())["result"].value("isError", false));
    m_Editor.Yaw = 2.0f;
    held.Restore();
    EXPECT_FLOAT_EQ(m_Editor.Yaw, glm::radians(90.0f));
}

TEST_F(McpBorrowedView, AQueuedRestoreCallsNothingOnceTheEditorIsGone)
{
    FakeEditor gone;
    std::optional<McpEditorViewSnapshot> snapshot;
    {
        McpServer server{ gone.Context() };
        snapshot = McpEditorViewSnapshot::Take(server.Context());
        (void)snapshot->GetActiveScene();
        ASSERT_EQ(gone.Calls, 1) << "the snapshot does not reach the live editor";
    }
    snapshot->Restore();
    EXPECT_FALSE(snapshot->GetActiveScene());
    EXPECT_EQ(gone.Calls, 1);
}

TEST_F(McpStaleGolden, AMinimizedEditorWritesNone)
{
    m_Editor.Iconified = []
    { return true; };
    ExpectRefused(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true } }));
}

// Visible, so only the timed-out wait knows that no frame rendered.
TEST_F(McpStaleGolden, AVisibleEditorThatRendersNothingWritesNone)
{
    m_Editor.Stalled = []
    { return true; };
    ExpectRefused(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true } }));
    ExpectRefused(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }));
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

// Frames complete, but the target is unready at every readback. The rounds share
// one deadline, so the camera is not held for a multiple of it.
TEST_F(McpStaleGolden, ATargetThatNeverTurnsReadyWritesNone)
{
    m_Editor.UnreadyUntilPoll = std::numeric_limits<int>::max();
    const auto start = Clock::now();
    ExpectRefused(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }));
    // The wait itself ends after 5 s. The rest is room for a starved thread: beside two
    // builds the call took 27 s.
    EXPECT_LT(Clock::now() - start, 60s);
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

TEST_F(McpStaleGolden, AGoldenCreatedDuringTheWaitIsNotReplaced)
{
    std::filesystem::remove(m_Golden);
    m_Editor.Stalled = [this]
    { return m_Editor.Yaw < 1.0f || !std::filesystem::exists(m_Golden); };
    const Json response = Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "camera", Pose() } }, [this]
                               {
        if (m_Editor.Yaw > 1.0f && !std::filesystem::exists(m_Golden))
            std::ofstream(m_Golden, std::ios::binary) << kSentinel; });
    EXPECT_TRUE(response["result"].value("isError", false)) << response.dump(2);
    EXPECT_EQ(Golden(), kSentinel);
}

TEST_F(McpStaleGolden, AWindowRestoredInsideTheWaitWritesTheRequestedPose)
{
    // Three seconds from the moment the camera moved, so past the 2 s after which
    // a stopping wait gives up, however late the worker started.
    std::optional<Clock::time_point> restoredAt;
    m_Editor.Iconified = [this, &restoredAt]
    {
        if (!restoredAt && m_Editor.Yaw > 1.0f)
            restoredAt = Clock::now() + 3s;
        return !restoredAt || Clock::now() < *restoredAt;
    };
    ExpectWritten(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }),
                  glm::radians(90.0f));
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

TEST_F(McpStaleGolden, ATargetThatTurnsUnreadyBeforeTheReadbackIsWaitedOutAgain)
{
    m_Editor.UnreadyUntilPoll = 6;
    ExpectWritten(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }),
                  glm::radians(90.0f));
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

// Frames render and the target is ready, but the camera is not where the call put it:
// the frame counter alone would take the picture for the requested pose.
TEST_F(McpStaleGolden, ACameraMovedAwayDuringTheWaitWritesNone)
{
    const auto response = Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }, [this]
                               {
        if (m_Editor.Yaw > 1.0f)
            m_Editor.Yaw = 2.5f; });
    ExpectRefused(response);
    EXPECT_NE(response.dump().find("another camera or scene"), std::string::npos) << response.dump(2);
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

// A second capture borrows the camera and puts it back once this call has looked at a
// frame, so the first readback always finds the other view.
TEST_F(McpStaleGolden, ACameraBorrowedDuringTheWaitIsWaitedOut)
{
    ExpectWritten(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }, [this]
                       {
        if (m_Editor.Yaw > 1.0f)
            m_Editor.Yaw = m_Editor.ViewReads < 2 ? 2.5f : glm::radians(90.0f); }),
                  glm::radians(90.0f));
    EXPECT_GE(m_Editor.ViewReads, 3);
    EXPECT_FLOAT_EQ(m_Editor.Yaw, kUserYaw);
}

// The other capture is gone again before this call first looks, but the requested view
// has been drawn for fewer frames in a row than the call asked to settle.
TEST_F(McpStaleGolden, SettleFramesAreCountedInARow)
{
    u64 returnedAt = 0;
    m_Editor.HoldForTheFirstReadback(10);
    ExpectWritten(Call("olo_render_compare_golden",
                       { { "goldenPath", "probe.png" }, { "rebase", true }, { "settleFrames", 10 }, { "camera", Pose() } }, [&]
                       {
        if (m_Editor.Yaw < 1.0f)
            return;
        // Away for the first frames of the wait, back before its tenth.
        if (returnedAt == 0 && m_Editor.Yaw < 2.0f)
            m_Editor.Yaw = 2.5f;
        else if (returnedAt == 0 && m_Editor.View.Frames >= 5)
        {
            m_Editor.Yaw = glm::radians(90.0f);
            returnedAt = m_Editor.Rendered;
        } }),
                  glm::radians(90.0f));
    ASSERT_NE(returnedAt, 0u);
    EXPECT_GE(m_Editor.RenderedAtCapture - returnedAt, 10u);
}

// The camera already stood at the requested pose, so its frames in a row reach back
// before the request, which cut the history. Half the updates draw nothing.
TEST_F(McpStaleGolden, SettleFramesAreRenderedAfterTheRequest)
{
    m_Editor.Yaw = m_Editor.RenderedYaw = glm::radians(90.0f);
    m_Editor.View = FakeEditor::Shown(m_Editor.Yaw);
    m_Editor.View.Frames = 50;
    m_Editor.Throttled = [this]
    { return m_Editor.Frame % 2 == 0; };
    m_Editor.HoldForTheFirstReadback(10);
    ExpectWritten(Call("olo_render_compare_golden",
                       { { "goldenPath", "probe.png" }, { "rebase", true }, { "settleFrames", 10 }, { "camera", Pose() } }),
                  glm::radians(90.0f));
    EXPECT_GE(m_Editor.RenderedAtCapture - m_Editor.RenderedAtRequest, 10u);
}

// Without a pose nothing cuts the history, so the frames in a row reach back before the
// request, and half the updates draw nothing.
TEST_F(McpStaleGolden, SettleFramesOfAnUnposedGoldenAreRenderedAfterTheRequest)
{
    m_Editor.View = FakeEditor::Shown(kUserYaw);
    m_Editor.View.Frames = m_Editor.View.Rendered = m_Editor.Rendered = 50;
    m_Editor.Throttled = [this]
    { return m_Editor.Frame % 2 == 0; };
    m_Editor.HoldForTheFirstReadback(10);
    ExpectWritten(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "settleFrames", 10 } }), kUserYaw);
    EXPECT_GE(m_Editor.RenderedAtCapture - m_Editor.RenderedAtRequest, 10u);
}

// Such a host answers the frame wait at once, so only the call's own deadline ends it.
// A call that never ends is cancelled here, and its error is not the refusal.
TEST_F(McpStaleGolden, AHostWithoutAFrameCounterEndsAtTheDeadline)
{
    EditorMcpContext context = m_Editor.Context();
    context.GetFrameIndex = nullptr;
    McpServer server{ std::move(context) };
    OloEngine::MCP::RegisterBuiltinTools(server);
    server.SetWriteConsentMode(OloEngine::MCP::WriteConsentMode::AllowSession);
    ASSERT_TRUE(StartOnAFreePort(server));
    m_Editor.Stalled = []
    { return true; };
    ExpectRefused(Call("olo_render_compare_golden", { { "goldenPath", "probe.png" }, { "rebase", true }, { "camera", Pose() } }, [&, giveUp = Clock::now() + 20s]
                       {
        if (Clock::now() > giveUp)
            Cancel(server); }, &server));
    server.Stop();
}

TEST(McpRenderedView, ShowsOnlyTheSameLiveSceneThroughTheSameCamera)
{
    using OloEngine::Ref;
    using OloEngine::Scene;
    using OloEngine::WeakRef;
    using OloEngine::MCP::Shows;
    Ref<Scene> scene = Ref<Scene>::Create();
    const Ref<Scene> other = Ref<Scene>::Create();
    McpRenderedView requested;
    requested.EditorCamera = true;
    requested.Pose.Position = { 100.0f, 2.0f, 3.0f };
    requested.HasScene = true;
    requested.SceneDrawn = WeakRef<Scene>(scene);
    EXPECT_TRUE(Shows(requested, requested));

    McpRenderedView rendered = requested;
    rendered.Pose.Position.x += 0.5f;
    EXPECT_FALSE(Shows(rendered, requested));
    McpRenderedView distant = requested;
    distant.Pose.Position.x = 10000.0f;
    rendered = distant;
    rendered.Pose.Position.x += 0.5f;
    EXPECT_FALSE(Shows(rendered, distant)) << "half a unit off is another picture, however far out the scene is";
    McpRenderedView turned = requested;
    turned.Pose.YawRadians = glm::radians(10'000'000.0f);
    rendered = turned;
    rendered.Pose.YawRadians = glm::radians(10'000'004.0f);
    EXPECT_FALSE(Shows(rendered, turned)) << "four degrees off is another picture, however many turns round";
    rendered = requested;
    rendered.Pose.FovDegrees += 1.0f;
    EXPECT_FALSE(Shows(rendered, requested));
    rendered = requested;
    rendered.SceneDrawn = WeakRef<Scene>(other);
    EXPECT_FALSE(Shows(rendered, requested));
    rendered = requested;
    rendered.EditorCamera = false;
    EXPECT_FALSE(Shows(rendered, requested)) << "a runtime camera drew it";

    // The settle frames of a view are the ones in a row, not all since the request.
    using OloEngine::MCP::NoteRenderedView;
    McpRenderedView last;
    NoteRenderedView(last, requested);
    NoteRenderedView(last, requested);
    EXPECT_EQ(last.Frames, 2u);
    NoteRenderedView(last, rendered);
    NoteRenderedView(last, requested);
    EXPECT_EQ(last.Frames, 1u);
    NoteRenderedView(last, requested);
    last.HistoryCut = true;
    NoteRenderedView(last, requested);
    EXPECT_EQ(last.Frames, 1u) << "the camera was placed where it already stood";
    NoteRenderedView(last, requested);
    EXPECT_EQ(last.Frames, 2u) << "one cut restarts the count once";

    scene.Reset();
    EXPECT_FALSE(Shows(requested, requested)) << "the scene is gone, so nothing says two frames drew the same one";
}
