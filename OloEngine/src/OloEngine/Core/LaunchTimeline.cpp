#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchTimeline.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Renderer/RenderCommand.h"

#include <array>

namespace OloEngine::LaunchTimeline
{
    namespace
    {
        Clock::time_point s_Entry;
        Clock::time_point s_LastPoll;
        bool s_Enabled = false;
        bool s_FirstPresent = true;
        bool s_FirstContent = true;
        bool s_LoadingShown = false;
        bool s_MenuShown = false;
        bool s_Opening = false;
        Frame s_Drawn = Frame::Other;

        std::array<Clock::duration, static_cast<sizet>(Activity::Count)> s_Durations{};

        double Milliseconds(Activity activity)
        {
            return std::chrono::duration<double, std::milli>(s_Durations[static_cast<sizet>(activity)]).count();
        }
    } // namespace

    ScopedActivity::ScopedActivity(const Activity activity) : m_Activity(activity)
    {
        if (LaunchProgressChannel::Active && s_Enabled && activity < Activity::Count)
            m_Start = Clock::now();
    }

    ScopedActivity::~ScopedActivity()
    {
        if (m_Start != Clock::time_point{})
            s_Durations[static_cast<sizet>(m_Activity)] += Clock::now() - m_Start;
    }

    void ReportPass(const std::string_view name, const double cpuMs)
    {
        if (s_Enabled && cpuMs >= 1.0)
            OLO_CORE_INFO("[LaunchPass] us={} cpu_ms={:.3f} name={}",
                          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - s_Entry).count(), cpuMs, name);
    }

    void ReportWork()
    {
        if (!s_Enabled)
            return;
        // Cumulative worker times can exceed elapsed time. Never add them
        // to the phase durations or ask for readiness inside a driver call.
        const auto stats = RenderCommand::GetPipelineReadiness();
        const auto& shaders = stats.Shaders;
        const auto& pipelines = stats.Pipelines;
        OLO_CORE_INFO("[LaunchWork] compiles={} compile_ms={:.3f} spirv_hits={} binary_hits={} links={} link_issue_ms={:.3f} "
                      "worker_pso={} worker_ms={:.3f} blocking_pso={} blocking_ms={:.3f} driver_hits={} "
                      "panel_ms={:.3f} forest_ms={:.3f} crowd_bake_ms={:.3f} compute_wait_ms={:.3f}",
                      shaders.SourceCompiles, shaders.SourceCompileMs, shaders.SpirvCacheHits, shaders.ProgramBinaryHits,
                      shaders.ProgramLinks, shaders.ProgramLinkIssueMs, pipelines.PreparedCreations, pipelines.PreparedCreateMs,
                      pipelines.BlockingCreations, pipelines.BlockingCreateMs, pipelines.DriverCacheHits,
                      Milliseconds(Activity::Panel), Milliseconds(Activity::Forest),
                      Milliseconds(Activity::Crowd), Milliseconds(Activity::ComputeWait));
    }

    void Begin(const Clock::time_point entry, const std::chrono::system_clock::time_point wall)
    {
        s_Entry = entry;
        s_Enabled = true;
        OLO_CORE_INFO("[LaunchEntry] unix_us={}", std::chrono::duration_cast<std::chrono::microseconds>(wall.time_since_epoch()).count());
        Mark("log_ready");
    }

    void Mark(const std::string_view event)
    {
        if (s_Enabled)
            OLO_CORE_INFO("[Launch] {} us={}", event, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - s_Entry).count());
    }

    void PollEvents()
    {
        if (!s_Enabled)
            return;
        const auto now = Clock::now();
        if (s_LastPoll != Clock::time_point{} && now - s_LastPoll >= std::chrono::milliseconds(100))
        {
            OLO_CORE_INFO("[LaunchPump] us={} gap_us={}",
                          std::chrono::duration_cast<std::chrono::microseconds>(now - s_Entry).count(),
                          std::chrono::duration_cast<std::chrono::microseconds>(now - s_LastPoll).count());
        }
        s_LastPoll = now;
    }

    void RequestScene(const bool restoring)
    {
        if (!s_Enabled || !s_MenuShown)
            return;
        Mark(restoring ? "load_request" : "new_request");
        s_Opening = true;
        s_LoadingShown = false;
        s_Drawn = Frame::Other;
    }

    void RefuseScene()
    {
        Mark("scene_refused");
        s_Opening = false;
        s_Drawn = Frame::Other;
    }

    void Drawn(const Frame frame)
    {
        if (!s_Enabled)
            return;
        s_Drawn = frame;
        if (frame == Frame::Shell && (!s_MenuShown || s_Opening))
            ReportWork();
    }

    void Presented()
    {
        if (!s_Enabled)
            return;
        if (s_FirstPresent)
        {
            s_FirstPresent = false;
            Mark("first_present");
        }
        // The runtime also swaps a plain clear during attach. Count it as a
        // present, but not as the first progress panel or interactive frame.
        if (s_FirstContent && s_Drawn != Frame::Other)
        {
            s_FirstContent = false;
            Mark("first_content");
        }
        if (s_Drawn == Frame::Loading && LaunchProgressChannel::Active)
        {
            const auto progress = LaunchProgressChannel::Active->Read();
            OLO_CORE_INFO("[LaunchProgress] us={} completed={} total={} phase={}",
                          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - s_Entry).count(),
                          progress.Completed, progress.Total, progress.Label);
        }
        if (s_Drawn == Frame::Loading && !s_LoadingShown)
        {
            s_LoadingShown = true;
            Mark("loading_present");
        }
        if (s_Drawn == Frame::Shell && !s_MenuShown)
        {
            s_MenuShown = true;
            Mark("menu_present");
        }
        if (s_Drawn == Frame::Shell && s_Opening)
        {
            Mark("playing_present");
            s_Enabled = false;
        }
        s_Drawn = Frame::Other;
    }
} // namespace OloEngine::LaunchTimeline
