// OLO_TEST_LAYER: unit
//
// The frame wait behind every capture tool, on an editor whose window is
// minimized (McpToolsCommon.h). Two rules, one per caller kind: a wait with a
// budget of minutes gives up after kParkedGrace (#1871), and a short wait keeps
// its whole budget, because a window restored within it still renders the frame
// the caller asked for.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "Automation/AutomationHost.h"
#include "MCP/McpServer.h"
#include "MCP/McpToolsCommon.h"

#include <chrono>
#include <functional>
#include <string>

namespace
{
    using OloEngine::Automation::AutomationArtifact;
    using OloEngine::Automation::IAutomationHost;
    using OloEngine::MCP::AwaitRenderedFrames;
    using OloEngine::MCP::EditorMcpContext;
    using OloEngine::MCP::FrameWait;
    using OloEngine::MCP::McpEditorLiveness;
    using OloEngine::MCP::OnMinimized;
    using OloEngine::MCP::WaitForRenderedFrames;
    using OloEngine::MCP::EditorLiveness::kParkedGrace;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    // An editor that was minimized when the wait began and is restored after
    // `minimizedFor`; from then on every poll finds one more frame.
    class ParkedHost final : public IAutomationHost
    {
      public:
        explicit ParkedHost(std::chrono::milliseconds minimizedFor)
            : m_RestoredAt(Clock::now() + minimizedFor)
        {
            m_Context.GetFrameIndex = [this]() -> u64
            { return m_Frame; };
            m_Context.IsCaptureUnready = []
            { return false; };
            m_Context.GetEditorLiveness = [this]
            {
                McpEditorLiveness liveness;
                liveness.Available = true;
                liveness.FrameIndex = m_Frame;
                liveness.Iconified = Clock::now() < m_RestoredAt;
                return liveness;
            };
        }

        [[nodiscard]] const EditorMcpContext& Context() const override
        {
            return m_Context;
        }
        [[nodiscard]] bool IsCurrentCallCancelled() const override
        {
            return false;
        }
        [[nodiscard]] bool PublishArtifact(AutomationArtifact /*artifact*/) override
        {
            return false;
        }

      protected:
        nlohmann::json MarshalReadOnMainThread(const std::function<nlohmann::json()>& readJob,
                                               std::chrono::milliseconds /*timeout*/) override
        {
            if (Clock::now() >= m_RestoredAt)
                ++m_Frame;
            return readJob();
        }
        void EmitProgressUpdate(f64 /*progress*/, f64 /*total*/, const std::string& /*message*/) const override {}

      private:
        Clock::time_point m_RestoredAt;
        u64 m_Frame = 10;
        EditorMcpContext m_Context;
    };
} // namespace

TEST(McpFrameWait, AShortWaitOutlastsAMinimizeLongerThanTheGrace)
{
    ParkedHost host(kParkedGrace + 500ms);
    EXPECT_TRUE(AwaitRenderedFrames(host, 10, 2))
        << "gave up on a window that came back inside the wait's own budget; the caller then reads a stale frame";
}

TEST(McpFrameWait, AStoppingWaitEndsAfterTheGraceAndReportsTheEditorsState)
{
    ParkedHost host(1h);
    McpEditorLiveness lastSeen;
    const auto start = Clock::now();
    EXPECT_EQ(WaitForRenderedFrames(host, 10, 1, 30s, OnMinimized::Stop, &lastSeen), FrameWait::Parked);
    const auto waited = Clock::now() - start;
    EXPECT_GE(waited, kParkedGrace);
    EXPECT_LT(waited, 20s);
    EXPECT_TRUE(lastSeen.Iconified);
    EXPECT_EQ(lastSeen.FrameIndex, 10u);
}

TEST(McpFrameWait, AWaitOnAMinimizedWindowTimesOutAtItsOwnBudget)
{
    ParkedHost host(1h);
    // Longer than the grace, so the cutoff of a stopping wait would show.
    constexpr auto kBudget = kParkedGrace + 500ms;
    const auto start = Clock::now();
    EXPECT_EQ(WaitForRenderedFrames(host, 10, 1, kBudget, OnMinimized::KeepWaiting), FrameWait::TimedOut);
    EXPECT_GE(Clock::now() - start, kBudget);
}
