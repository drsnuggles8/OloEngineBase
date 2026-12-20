#include "OloEnginePCH.h"
#include "RendererProfiler.h"
#include "DebugUtils.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderCommand.h"

#include <algorithm>
#include <cfloat>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace OloEngine
{
    namespace
    {
        thread_local RendererProfiler::RecordingStats* s_RecordingStats = nullptr;
    }

    void RendererProfiler::RecordingStats::Reset()
    {
        Counters.fill(0);
        InstancedDraws.Reset();
    }

    void RendererProfiler::RecordingStats::Publish()
    {
        OLO_CORE_ASSERT(!s_RecordingStats, "Publish profiler writes after the join");
        auto& profiler = RendererProfiler::GetInstance();
        for (sizet index = 0; index < Counters.size(); ++index)
        {
            if (Counters[index] != 0u)
                profiler.IncrementCounter(static_cast<MetricType>(index), Counters[index]);
        }
        for (auto& record : InstancedDraws)
            profiler.m_InstancedDrawRecords.Add(std::move(record));
        Reset();
    }

    RendererProfiler::ScopedRecordingStats::ScopedRecordingStats(RecordingStats& stats)
        : m_Previous(s_RecordingStats)
    {
        s_RecordingStats = &stats;
    }

    RendererProfiler::ScopedRecordingStats::~ScopedRecordingStats()
    {
        s_RecordingStats = m_Previous;
    }

    RendererProfiler& RendererProfiler::GetInstance()
    {
        static RendererProfiler s_Instance;
        return s_Instance;
    }

    void RendererProfiler::Initialize()
    {
        OLO_PROFILE_FUNCTION();
        ++m_FrameHistoryGeneration;
        // Initialize performance counters
        for (u32 i = 0; i < static_cast<u32>(std::to_underlying(MetricType::COUNT)); ++i)
        {
            m_Counters[(MetricType)i] = PerformanceCounter{};
            m_Counters[(MetricType)i].Reset(); // sets m_Min = DBL_MAX etc.
        }

        // Initialize frame history
        m_FrameHistory.SetNum(OLO_FRAME_HISTORY_SIZE, EAllowShrinking::No);

        m_LastUpdateTime = DebugUtils::GetCurrentTimeSeconds();
        m_LastFrameTime = std::chrono::high_resolution_clock::now();

        OLO_CORE_INFO("Renderer Profiler initialized");
    }

    void RendererProfiler::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        m_Counters.clear();
        m_CustomTimings.clear();
        m_CascadeTerrainDraws.Reset();
        m_FrameHistory.Reset();
        m_CompletedFrameObserver = {};
        m_CompletedTraceId = 0;

        OLO_CORE_INFO("Renderer Profiler shutdown");
    }
    const RendererProfiler::PerformanceCounter& RendererProfiler::GetCounter(MetricType type) const
    {
        // Declared for years, defined here for the first time: the #1337 tests
        // read the GPUTime aggregate through it. A metric that has never been
        // sampled reads as an empty counter rather than inserting one.
        static const PerformanceCounter s_Empty{};
        const auto it = m_Counters.find(type);
        return it == m_Counters.end() ? s_Empty : it->second;
    }

    void RendererProfiler::Reset()
    {
        OLO_PROFILE_FUNCTION();
        ++m_FrameHistoryGeneration;

        for (auto& [type, counter] : m_Counters)
        {
            counter.Reset();
        }
        m_CustomTimings.clear();
        m_CascadeTerrainDraws.Reset();
        m_FrameHistory.Reset();
        m_FrameHistory.SetNum(OLO_FRAME_HISTORY_SIZE, EAllowShrinking::No);
        m_HistoryIndex = 0;
        m_LastWrittenHistoryIndex = 0;

        // Reset current frame data
        m_CurrentFrame = {};
        m_PreviousFrame = {};
        m_LastCompletedFrame = {};
        m_LastCompletedFrameNumber = 0;
        m_CompletedFrameObserver = {};
        m_CompletedTraceId = 0;
        m_HasCompletedFrame = false;
        m_PendingPostFrameGPUWaitTime = 0.0;

        // Reset timing data
        m_FrameStartTime = std::chrono::high_resolution_clock::now();
        m_LastFrameTime = m_FrameStartTime;

        OLO_CORE_INFO("Renderer Profiler reset");
    }
    void RendererProfiler::BeginFrame()
    {
        OLO_PROFILE_FUNCTION();
        m_FrameStartTime = std::chrono::high_resolution_clock::now();
        ++m_FrameNumber;

        // The wall-clock delta since the last BeginFrame() is the PREVIOUS
        // frame's true total duration: its CPU submission + GPU fence wait,
        // PLUS everything that happens after its EndFrame() and before this
        // call (SwapBuffers/vsync, frame-rate pacing, next frame's CPU-side
        // prep). EndFrame() already finalized that previous frame's
        // CPUTime/GPUTime/history entry *before* any of that post-render time
        // had elapsed, so this frame-time value — and any post-frame GPU wait
        // reported via AddPostFrameGPUWaitTime() (e.g. SwapBuffers blocking)
        // — can only be attributed correctly here, patched into the
        // already-recorded previous frame, rather than stamped onto the
        // frame that's only just starting. Without this the MCP/UI snapshot
        // paired frame N-1's frame time with frame N's CPU time, which could
        // read as cpuMs > frameTimeMs whenever frame times swing (#519).
        const f64 frameTime = std::chrono::duration<f64, std::milli>(m_FrameStartTime - m_LastFrameTime).count();
        if (m_HasCompletedFrame)
        {
            const f64 patchedWait = m_PreviousFrame.m_GPUWaitTime + m_PendingPostFrameGPUWaitTime;
            const f64 patchedPresent = m_PreviousFrame.m_PresentWaitTime + m_PendingPostFrameGPUWaitTime;
            m_PreviousFrame.m_FrameTime = frameTime;
            m_PreviousFrame.m_GPUWaitTime = patchedWait;
            // The post-frame wait is a PRESENT wait specifically (SwapBuffers /
            // vsync), so it lands in that half rather than inflating the fence
            // figure it has nothing to do with (#1337 criterion 2).
            m_PreviousFrame.m_PresentWaitTime = patchedPresent;

            if (!m_FrameHistory.IsEmpty())
            {
                m_FrameHistory[m_LastWrittenHistoryIndex].m_FrameTime = frameTime;
                m_FrameHistory[m_LastWrittenHistoryIndex].m_GPUWaitTime = patchedWait;
                m_FrameHistory[m_LastWrittenHistoryIndex].m_PresentWaitTime = patchedPresent;
            }

            m_Counters[MetricType::FrameTime].AddSample(frameTime);
            m_Counters[MetricType::GPUWaitTime].AddSample(patchedWait);

            // m_PreviousFrame is now fully self-consistent (every field
            // describes the same completed frame) — publish it.
            m_LastCompletedFrame = m_PreviousFrame;
            m_LastCompletedFrameNumber = m_FrameNumber - 1u;
            if (m_CompletedFrameObserver)
                m_CompletedFrameObserver(static_cast<u64>(m_FrameNumber - 1u));
        }
        m_PendingPostFrameGPUWaitTime = 0.0;
        m_LastFrameTime = m_FrameStartTime;

        // Live estimate for UI consumers reading m_CurrentFrame mid-frame;
        // corrected to this frame's own value at the next BeginFrame() above.
        m_CurrentFrame.m_FrameTime = frameTime;

        // Reset frame counters
        m_CurrentFrame.m_GPUWaitTime = 0.0;
        m_CurrentFrame.m_FenceWaitTime = 0.0;
        m_CurrentFrame.m_PresentWaitTime = 0.0;
        m_CurrentFrame.m_DrawCalls = 0;
        m_CurrentFrame.m_AnimatedSubmeshPackets = 0;
        m_CurrentFrame.m_CrowdMembersSubmitted = 0;
        m_CurrentFrame.m_CrowdInputBytes = 0;
        m_CurrentFrame.m_SkinnedBatchedCommands = 0;
        m_CurrentFrame.m_AnimatedSubmissionMs = 0.0;
        m_CurrentFrame.m_StateChanges = 0;
        m_CurrentFrame.m_ShaderBinds = 0;
        m_CurrentFrame.m_TextureBinds = 0;
        m_CurrentFrame.m_BufferBinds = 0;
        m_CurrentFrame.m_VerticesRendered = 0;
        m_CurrentFrame.m_TrianglesRendered = 0;
        m_CurrentFrame.m_CommandPackets = 0;
        m_CurrentFrame.m_SortingTime = 0.0;
        m_CurrentFrame.m_CullingTime = 0.0;
        m_CurrentFrame.m_InstancedDrawCalls = 0;
        m_CurrentFrame.m_InstancesRendered = 0;
        m_CurrentFrame.m_InstancesBatched = 0;
        m_CurrentFrame.m_GPUScene = {};
        m_CurrentFrame.m_GPUSceneLinkedDraws = 0;
        m_CurrentFrame.m_GPUSceneUnlinkedDraws = 0;
        m_CurrentFrame.m_GPUSceneConsumedDraws = 0;
        m_CurrentFrame.m_GPUSceneFallbackDraws = 0;
        // m_ParallelRecording and m_AsyncCompute are deliberately NOT zeroed
        // here: the backend only reports them once the frame's regions have
        // joined and its batches have submitted, so EndFrame() is the sole
        // writer. Until then the previous frame's block stays as
        // the live estimate that RenderUI() and CaptureFrame() read mid-frame,
        // the same convention as m_FrameTime above.

        // Drop last frame's per-call instance breakdown. Recording is opt-in
        // so this is empty most of the time; clearing unconditionally keeps
        // the cost negligible and stops stale data from polluting the UI
        // when the toggle is flipped on mid-session.
        m_InstancedDrawRecords.Reset();
        m_CascadeTerrainDraws.Reset();
    }

    void RendererProfiler::EndFrame()
    {
        OLO_PROFILE_FUNCTION();

        // Calculate CPU frame time. The BeginFrame->EndFrame bracket is wall
        // time and includes any glClientWaitSync fence waits (accumulated into
        // m_GPUWaitTime via AddGPUWaitTime); subtract them so m_CPUTime reflects
        // actual CPU work — the wait is GPU-bound stall time, not CPU cost.
        auto frameEndTime = std::chrono::high_resolution_clock::now();
        const f64 wallMs = std::chrono::duration<f64, std::milli>(frameEndTime - m_FrameStartTime).count();
        m_CurrentFrame.m_CPUTime = std::max(0.0, wallMs - m_CurrentFrame.m_GPUWaitTime);

        // Pull the parallel command recorder's frame telemetry (issue #806,
        // ADR 0011 amendment (92)) now, while every region of this frame has
        // joined and the backend has not yet reset its counters for the next
        // frame. Pulled rather than pushed: the backend has no reason to know
        // the profiler exists. Zeros on OpenGL (the facade default); on
        // Vulkan with the lever off only InlineRegions counts.
        m_CurrentFrame.m_ParallelRecording = RenderCommand::GetParallelRecordingStats();
        // #808, same point and same argument: the backend counts what
        // crossed to the compute queue and what declined, and has no reason
        // to know the profiler exists.
        m_CurrentFrame.m_AsyncCompute = RenderCommand::GetAsyncComputeStats();

        // GPU Scene consumption (issue #994), pulled for the same reason: the
        // dispatcher counts what actually read a record, and it has no reason
        // to know the profiler exists. Pulled here rather than in EndScene
        // because dispatch runs after EndScene.
        // Indirect draws read the compacted SSBO, bypassing CPU replay.
        const auto& culls = Renderer3D::GetStats();
        m_CurrentFrame.m_GPUSceneConsumedDraws = CommandDispatch::GetGPUSceneConsumedDrawCount() + culls.LinkedCullBatches;
        m_CurrentFrame.m_GPUSceneFallbackDraws = CommandDispatch::GetGPUSceneFallbackDrawCount() + culls.FallbackCullBatches;

        // The ring only exists between Initialize() and Shutdown(): Shutdown()
        // CLEARS m_FrameHistory and only Initialize() sizes it again, so a frame
        // ended after a renderer teardown that was not followed by a matching
        // init indexes an empty vector. That is a lifecycle bug in the caller,
        // not something to absorb — but it used to surface as a raw
        // out-of-range subscript inside operator[], one frame deep in whatever
        // scene happened to be rendering, with nothing naming the profiler.
        // Say so, restore the invariant, and keep the frame.
        if (m_FrameHistory.Num() != OLO_FRAME_HISTORY_SIZE)
        {
            OLO_CORE_ERROR("RendererProfiler::EndFrame with a frame history of {0} entries (expected {1}): "
                           "EndFrame ran after Shutdown() with no matching Initialize(). Re-sizing the ring; "
                           "the history before this frame is gone.",
                           m_FrameHistory.Num(), OLO_FRAME_HISTORY_SIZE);
            m_FrameHistory.Reset();
            m_FrameHistory.SetNum(OLO_FRAME_HISTORY_SIZE, EAllowShrinking::No);
            ++m_FrameHistoryGeneration;
            m_HistoryIndex = 0;
            m_LastWrittenHistoryIndex = 0;
        }

        // Store frame data in history. FrameTime and any post-frame GPU wait
        // (SwapBuffers etc.) aren't known yet — the next BeginFrame() patches
        // both fields into this exact slot and into m_PreviousFrame once they
        // are (see there), so their counter samples are added there too.
        m_FrameHistory[m_HistoryIndex] = m_CurrentFrame;
        m_LastWrittenHistoryIndex = m_HistoryIndex;
        m_HistoryIndex = (m_HistoryIndex + 1) % OLO_FRAME_HISTORY_SIZE;

        // Update performance counters
        m_Counters[MetricType::CPUTime].AddSample(m_CurrentFrame.m_CPUTime);
        // Only a MEASURED frame becomes a sample (#1337). Feeding an unmeasured
        // frame's 0.0 into the counter poisons the aggregate for the rest of
        // the session: Min sticks at 0.00 ms after the first Pending frame and
        // never recovers, because nothing will ever beat it. The history plot
        // is fed from m_FrameHistory below and has the same hole; it is left
        // alone deliberately, because a trend line with a gap at the unmeasured
        // frames is what an honest trend line looks like, and the plot has no
        // way to draw "no data" (see the GPUTimeStatus column in the CSV
        // export for the per-frame truth).
        // And only ONCE per resolved frame: a stalled pool republishes its
        // last measurement with a growing age (see SetFrameGpuSample).
        const bool alreadySampled =
            m_CurrentFrame.m_GPUTimeFrameId != 0 && m_CurrentFrame.m_GPUTimeFrameId == m_LastSampledGpuFrameId;
        if (m_CurrentFrame.m_GPUTimeStatus == GpuTimingStatus::Valid && !alreadySampled)
        {
            m_Counters[MetricType::GPUTime].AddSample(m_CurrentFrame.m_GPUTime);
            m_LastSampledGpuFrameId = m_CurrentFrame.m_GPUTimeFrameId;
        }
        m_Counters[MetricType::DrawCalls].AddSample(m_CurrentFrame.m_DrawCalls);
        m_Counters[MetricType::StateChanges].AddSample(m_CurrentFrame.m_StateChanges);
        m_Counters[MetricType::ShaderBinds].AddSample(m_CurrentFrame.m_ShaderBinds);
        m_Counters[MetricType::TextureBinds].AddSample(m_CurrentFrame.m_TextureBinds);
        m_Counters[MetricType::BufferBinds].AddSample(m_CurrentFrame.m_BufferBinds);
        m_Counters[MetricType::VerticesRendered].AddSample(m_CurrentFrame.m_VerticesRendered);
        m_Counters[MetricType::TrianglesRendered].AddSample(m_CurrentFrame.m_TrianglesRendered);
        m_Counters[MetricType::CommandPackets].AddSample(m_CurrentFrame.m_CommandPackets);
        m_Counters[MetricType::SortingTime].AddSample(m_CurrentFrame.m_SortingTime);
        m_Counters[MetricType::CullingTime].AddSample(m_CurrentFrame.m_CullingTime);
        m_Counters[MetricType::InstancedDrawCalls].AddSample(m_CurrentFrame.m_InstancedDrawCalls);
        m_Counters[MetricType::InstancesRendered].AddSample(m_CurrentFrame.m_InstancesRendered);
        m_Counters[MetricType::InstancesBatched].AddSample(m_CurrentFrame.m_InstancesBatched);

        // Move current to previous — FrameTime/GPUWaitTime patched at the
        // next BeginFrame() once they're known (see there).
        m_PreviousFrame = m_CurrentFrame;
        m_HasCompletedFrame = true;
    }

    void RendererProfiler::AddTimingSample(const std::string& name, f64 timeMs, MetricType type)
    {
        m_CustomTimings[name].AddSample(timeMs);

        // Also add to the appropriate metric type
        if (type == MetricType::CPUTime)
            m_CurrentFrame.m_CPUTime += timeMs;
        else if (type == MetricType::GPUTime)
            m_CurrentFrame.m_GPUTime += timeMs;
        else if (type == MetricType::SortingTime)
            m_CurrentFrame.m_SortingTime += timeMs;
        else if (type == MetricType::CullingTime)
            m_CurrentFrame.m_CullingTime += timeMs;
        else
        {
            // No additional handling required.
        }
    }

    void RendererProfiler::IncrementCounter(MetricType type, u32 value)
    {
        if (s_RecordingStats)
        {
            s_RecordingStats->Counters[static_cast<sizet>(type)] += value;
            return;
        }
        OLO_CORE_ASSERT(!RenderCommand::IsRecordingParallelItem(), "Recording item has no profiler state");
        switch (type)
        {
            case MetricType::DrawCalls:
                m_CurrentFrame.m_DrawCalls += value;
                break;
            case MetricType::StateChanges:
                m_CurrentFrame.m_StateChanges += value;
                break;
            case MetricType::ShaderBinds:
                m_CurrentFrame.m_ShaderBinds += value;
                break;
            case MetricType::TextureBinds:
                m_CurrentFrame.m_TextureBinds += value;
                break;
            case MetricType::BufferBinds:
                m_CurrentFrame.m_BufferBinds += value;
                break;
            case MetricType::VerticesRendered:
                m_CurrentFrame.m_VerticesRendered += value;
                break;
            case MetricType::TrianglesRendered:
                m_CurrentFrame.m_TrianglesRendered += value;
                break;
            case MetricType::CommandPackets:
                m_CurrentFrame.m_CommandPackets += value;
                break;
            case MetricType::InstancedDrawCalls:
                m_CurrentFrame.m_InstancedDrawCalls += value;
                break;
            case MetricType::InstancesRendered:
                m_CurrentFrame.m_InstancesRendered += value;
                break;
            case MetricType::InstancesBatched:
                m_CurrentFrame.m_InstancesBatched += value;
                break;
            default:
                break;
        }
    }

    void RendererProfiler::SetValue(MetricType type, f64 value)
    {
        switch (type)
        {
            case MetricType::GPUTime:
                // A caller that sets a bare number is asserting it is a real
                // one; the validity-carrying path is SetFrameGpuSample.
                m_CurrentFrame.m_GPUTime = value;
                m_CurrentFrame.m_GPUTimeStatus = GpuTimingStatus::Valid;
                break;
            case MetricType::GPUWaitTime:
                // FrameData documents m_GPUWaitTime as the SUM of the fence and
                // present waits, so setting the aggregate alone would leave the
                // three fields disagreeing in the CSV and in every MCP reply.
                // A caller that names "GPU wait" without naming a cause means
                // the fence — that is what this metric meant before #1337 split
                // it, and AddGPUWaitTime attributes the same way.
                m_CurrentFrame.m_GPUWaitTime = value;
                m_CurrentFrame.m_FenceWaitTime = value;
                m_CurrentFrame.m_PresentWaitTime = 0.0;
                break;
            default:
                break;
        }
    }

    void RendererProfiler::RenderUI(bool* open)
    {
        OLO_PROFILE_FUNCTION();

        if (!open || *open)
        {
            ImGui::Begin("Renderer Performance Profiler", open, ImGuiWindowFlags_MenuBar);

            // Menu bar
            if (ImGui::BeginMenuBar())
            {
                if (ImGui::BeginMenu("Options"))
                {
                    ImGui::MenuItem("Enable GPU Timing", nullptr, &m_EnableGPUTiming);
                    ImGui::MenuItem("Show Advanced Metrics", nullptr, &m_ShowAdvancedMetrics);
                    ImGui::MenuItem("Auto Analyze Bottlenecks", nullptr, &m_AutoAnalyzeBottlenecks);
                    ImGui::MenuItem("Pause Updates", nullptr, &m_PauseUpdates);

                    ImGui::Separator();
                    ImGui::SliderFloat("Target Frame Rate", &m_TargetFrameRate, 30.0f, 144.0f, "%.0f FPS");

                    ImGui::Separator();
                    if (ImGui::Button("Export CSV"))
                    {
                        ExportToCSV("renderer_performance.csv");
                    }

                    ImGui::EndMenu();
                }
                ImGui::EndMenuBar();
            }

            // Tab bar
            if (ImGui::BeginTabBar("ProfilerTabs"))
            {
                if (ImGui::BeginTabItem("Overview"))
                {
                    RenderOverviewTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Detailed Timing"))
                {
                    RenderDetailedTimingTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Bottleneck Analysis"))
                {
                    RenderBottleneckAnalysisTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Counters"))
                {
                    RenderCountersTab();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("History"))
                {
                    RenderHistoryTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Frame Capture"))
                {
                    RenderFrameCaptureTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Frame Compare"))
                {
                    RenderFrameComparisonTab();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Instanced Draws"))
                {
                    RenderInstancedDrawsTab();
                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }

            ImGui::End();
        }
    }

    void RendererProfiler::RenderOverviewTab() const
    {
        // Frame rate and timing overview
        f32 currentFPS = CalculateFrameRate();
        f32 avgFrameTime = CalculateAverageFrameTime();

        ImGui::Text("Frame Rate: %.1f FPS", currentFPS);
        ImGui::SameLine();
        if (currentFPS < m_TargetFrameRate * 0.95f)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "(Below Target)");
        }
        else
        {
            ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.3f, 1.0f), "(On Target)");
        }

        ImGui::Text("Frame Time: %.2f ms (avg: %.2f ms)", m_CurrentFrame.m_FrameTime, avgFrameTime);
        ImGui::Text("CPU Time: %.2f ms", m_CurrentFrame.m_CPUTime);

        if (m_EnableGPUTiming)
        {
            // An unmeasured frame shows the REASON, not "0.00 ms" and a 0%
            // utilization bar (#1337). Both of those read as a GPU sitting
            // idle, which is the opposite of what a dropped readback means.
            const bool gpuTimeValid = m_CurrentFrame.m_GPUTimeStatus == GpuTimingStatus::Valid;
            if (!gpuTimeValid)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "GPU Time: unavailable (%s)",
                                   std::string(ToString(m_CurrentFrame.m_GPUTimeStatus)).c_str());
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s",
                                      std::string(DescribeGpuTimingStatus(m_CurrentFrame.m_GPUTimeStatus)).c_str());
            }
            else
            {
                ImGui::Text("GPU Time: %.2f ms", m_CurrentFrame.m_GPUTime);
            }

            // CPU vs GPU utilization
            f32 cpuPercent = (f32)(m_CurrentFrame.m_CPUTime / m_CurrentFrame.m_FrameTime * 100.0);
            f32 gpuPercent = (f32)(m_CurrentFrame.m_GPUTime / m_CurrentFrame.m_FrameTime * 100.0);

            ImGui::Separator();
            ImGui::Text("CPU Utilization: %.1f%%", cpuPercent);
            ImGui::ProgressBar(cpuPercent / 100.0f, ImVec2(0.0f, 0.0f));

            if (!gpuTimeValid)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "GPU Utilization: unknown");
            }
            else
            {
                ImGui::Text("GPU Utilization: %.1f%%", gpuPercent);
                ImGui::ProgressBar(gpuPercent / 100.0f, ImVec2(0.0f, 0.0f));
            }

            // Fence waits and the SwapBuffers span are shown apart (#1337
            // criterion 2). The fence half means the GPU is behind; the swap
            // half is vsync on OpenGL and the frame's own render on Vulkan.
            ImGui::Text("GPU wait: %.2f ms fence / %.2f ms swap", m_CurrentFrame.m_FenceWaitTime,
                        m_CurrentFrame.m_PresentWaitTime);
        }

        ImGui::Separator();

        // Key performance metrics
        ImGui::Text("Draw Calls: %u", m_CurrentFrame.m_DrawCalls);
        ImGui::Text("State Changes: %u", m_CurrentFrame.m_StateChanges);
        ImGui::Text("Vertices: %u", m_CurrentFrame.m_VerticesRendered);
        ImGui::Text("Triangles: %u", m_CurrentFrame.m_TrianglesRendered);

        if (m_ShowAdvancedMetrics)
        {
            ImGui::Separator();
            ImGui::Text("Command Packets: %u", m_CurrentFrame.m_CommandPackets);
            ImGui::Text("Sorting Time: %.2f ms", m_CurrentFrame.m_SortingTime);
            ImGui::Text("Culling Time: %.2f ms", m_CurrentFrame.m_CullingTime);
            ImGui::Text("Shader Binds: %u", m_CurrentFrame.m_ShaderBinds);
            ImGui::Text("Texture Binds: %u", m_CurrentFrame.m_TextureBinds);
            ImGui::Text("Buffer Binds: %u", m_CurrentFrame.m_BufferBinds);
            ImGui::SeparatorText("GPU Scene");
            const auto& gpuScene = m_CurrentFrame.m_GPUScene;
            ImGui::Text("Extraction: %.3f ms", gpuScene.m_ExtractionTimeMs);
            ImGui::Text("Upload: %llu bytes; growth events: %u",
                        static_cast<unsigned long long>(gpuScene.m_UploadBytes), gpuScene.m_BufferGrowthEvents);
            const auto kindRow = [](std::string_view name, const GPUSceneKindStats& kind)
            {
                ImGui::Text("%.*s: %u live / %u slots / %u GPU capacity; %u free / %u retiring; %llu bytes",
                            static_cast<int>(name.size()), name.data(), kind.m_Live, kind.m_SlotCount,
                            kind.m_BufferCapacity, kind.m_FreeSlots, kind.m_RetiredSlots,
                            static_cast<unsigned long long>(kind.m_UploadBytes));
            };
            kindRow("Instances", gpuScene.m_Instances);
            kindRow("Geometries", gpuScene.m_Geometries);
            kindRow("Materials", gpuScene.m_Materials);
            kindRow("Lights", gpuScene.m_Lights);
            kindRow("Environments", gpuScene.m_Environments);
            ImGui::Text("Draw links: %u resolved / %u unresolved",
                        m_CurrentFrame.m_GPUSceneLinkedDraws, m_CurrentFrame.m_GPUSceneUnlinkedDraws);
            ImGui::Text("Draws through records: %u consumed / %u fell back",
                        m_CurrentFrame.m_GPUSceneConsumedDraws, m_CurrentFrame.m_GPUSceneFallbackDraws);
            ImGui::Text("Unsupported submissions: %u", gpuScene.m_UnsupportedTotal);
            const auto unsupportedCategoryCount = gpuScene.m_UnsupportedCounts.size();
            for (sizet category = 0; category < unsupportedCategoryCount; ++category)
            {
                const u32 count = gpuScene.m_UnsupportedCounts[category];
                if (count == 0)
                {
                    continue;
                }
                const auto reason = static_cast<GPUSceneUnsupportedCategory>(category);
                ImGui::BulletText("%s: %u", GetGPUSceneUnsupportedCategoryName(reason), count);
            }
            ImGui::SeparatorText("Parallel Recording");
            const auto& parallel = m_CurrentFrame.m_ParallelRecording;
            ImGui::Text("Regions: %u forked / %u inline", parallel.Regions, parallel.InlineRegions);
            ImGui::Text("Secondaries executed: %u", parallel.SecondariesExecuted);
            ImGui::Text("Worker record: %.3f ms summed; region wall: %.3f ms", parallel.WorkerRecordMs, parallel.RegionWallMs);
            ImGui::Text("Join wait: %.3f ms", parallel.JoinWaitMs);
            if (ImGui::TreeNode("Recording regions and items"))
            {
                for (sizet regionIndex = 0; regionIndex < parallel.RegionTimings.Num(); ++regionIndex)
                {
                    const auto& region = parallel.RegionTimings[regionIndex];
                    ImGui::PushID(static_cast<int>(regionIndex));
                    if (ImGui::TreeNode("region", "%s (%s): %.3f ms wall, %.3f ms join",
                                        region.PassName.IsEmpty() ? "Unlabelled" : *region.PassName,
                                        region.Parallel ? "parallel" : "inline", region.RegionWallMs, region.JoinWaitMs))
                    {
                        for (sizet item = 0; item < region.ItemRecordMs.Num(); ++item)
                        {
                            const char* name = item < region.ItemPassNames.Num() ? *region.ItemPassNames[item] : "Item";
                            ImGui::BulletText("%s %zu: %.3f ms", name, item, region.ItemRecordMs[item]);
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
            if (parallel.MergeConflicts > 0)
            {
                // Two items transitioned one subresource differently
                // (amendment (92) rule 5): a bug in the pass that forked.
                ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Merge conflicts: %u (bug in the forking pass)", parallel.MergeConflicts);
            }
            else
            {
                ImGui::Text("Merge conflicts: 0");
            }
        }

        // Quick performance indicators
        ImGui::Separator();
        ImGui::Text("Performance Indicators:");

        // High draw call count warning
        if (m_CurrentFrame.m_DrawCalls > 1000)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), "⚠ High draw call count");
        }

        // High state change warning
        if (m_CurrentFrame.m_StateChanges > 500)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), "⚠ High state change count");
        }

        // Low triangle to draw call ratio
        if (m_CurrentFrame.m_DrawCalls > 0)
        {
            f32 trianglesPerDraw = (f32)m_CurrentFrame.m_TrianglesRendered / (f32)m_CurrentFrame.m_DrawCalls;
            if (trianglesPerDraw < 100.0f)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), "⚠ Low triangles per draw call (%.1f)", trianglesPerDraw);
            }
        }
    }

    void RendererProfiler::RenderDetailedTimingTab() const
    {
        ImGui::Text("Custom Timing Samples:");

        if (ImGui::BeginTable("TimingTable", 5, ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Average", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Min", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableHeadersRow();

            for (const auto& [name, counter] : m_CustomTimings)
            {
                ImGui::TableNextRow();

                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%s", name.c_str());

                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.2f ms", counter.m_Value);

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.2f ms", counter.m_Average);

                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%.2f ms", counter.m_Min == DBL_MAX ? 0.0 : counter.m_Min);

                ImGui::TableSetColumnIndex(4);
                ImGui::Text("%.2f ms", counter.m_Max);
            }

            ImGui::EndTable();
        }
    }

    void RendererProfiler::RenderBottleneckAnalysisTab() const
    {
        if (m_AutoAnalyzeBottlenecks)
        {
            BottleneckInfo bottleneck = AnalyzeBottlenecks();

            ImGui::Text("Bottleneck Analysis:");
            ImGui::Separator();

            // Display bottleneck type with color coding
            ImVec4 color;
            switch (bottleneck.m_Type)
            {
                case BottleneckInfo::CPU_Bound:
                    color = ImVec4(1.0f, 0.5f, 0.0f, 1.0f);
                    break;
                case BottleneckInfo::GPU_Bound:
                    color = ImVec4(1.0f, 0.0f, 0.5f, 1.0f);
                    break;
                case BottleneckInfo::Memory_Bound:
                    color = ImVec4(0.5f, 0.0f, 1.0f, 1.0f);
                    break;
                case BottleneckInfo::IO_Bound:
                    color = ImVec4(0.0f, 0.5f, 1.0f, 1.0f);
                    break;
                case BottleneckInfo::Balanced:
                    color = ImVec4(0.0f, 1.0f, 0.0f, 1.0f);
                    break;
            }

            const char* typeNames[] = { "CPU Bound", "GPU Bound", "Memory Bound", "I/O Bound", "Balanced" };
            ImGui::TextColored(color, "Primary Bottleneck: %s", typeNames[(i32)bottleneck.m_Type]);
            ImGui::Text("Confidence: %.1f%%", bottleneck.m_Confidence * 100.0f);

            ImGui::Separator();
            ImGui::Text("Description:");
            ImGui::TextWrapped("%s", *bottleneck.m_Description);

            if (!bottleneck.m_Recommendations.IsEmpty())
            {
                ImGui::Separator();
                ImGui::Text("Recommendations:");
                for (const auto& recommendation : bottleneck.m_Recommendations)
                {
                    ImGui::BulletText("%s", *recommendation);
                }
            }
        }
        else
        {
            ImGui::Text("Automatic bottleneck analysis is disabled.");
            ImGui::Text("Enable it in the Options menu to see analysis.");
        }

        // Manual analysis tools
        ImGui::Separator();
        ImGui::Text("Manual Analysis Tools:");

        if (ImGui::Button("Analyze Current Frame"))
        {
            // Trigger manual analysis
        }

        if (ImGui::Button("Compare with Previous Frame"))
        {
            // Compare frames
        }
    }

    void RendererProfiler::RenderCountersTab()
    {
        ImGui::Text("Performance Counters:");

        if (ImGui::BeginTable("CountersTable", 6, ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Average", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Min", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Samples", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableHeadersRow();

            for (u32 i = 0; i < static_cast<u32>(std::to_underlying(MetricType::COUNT)); ++i)
            {
                MetricType type = (MetricType)i;
                const auto& counter = m_Counters.at(type);

                ImGui::TableNextRow();

                ImGui::TableSetColumnIndex(0);
                ImVec4 color = GetMetricTypeColor(type);
                ImGui::TextColored(color, "%s", GetMetricTypeName(type).data());

                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.2f %s", counter.m_Value, GetMetricTypeUnit(type).data());

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.2f %s", counter.m_Average, GetMetricTypeUnit(type).data());

                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%.2f %s", counter.m_Min == DBL_MAX ? 0.0 : counter.m_Min, GetMetricTypeUnit(type).data());

                ImGui::TableSetColumnIndex(4);
                ImGui::Text("%.2f %s", counter.m_Max, GetMetricTypeUnit(type).data());

                ImGui::TableSetColumnIndex(5);
                ImGui::Text("%u", counter.m_SampleCount);
            }

            ImGui::EndTable();
        }
    }

    void RendererProfiler::RenderHistoryTab()
    {
        ImGui::Text("Performance History (Last %d frames):", OLO_FRAME_HISTORY_SIZE);

        // Extract data for plotting
        TArray<f32> frameTimeData;
        frameTimeData.SetNumZeroed(OLO_FRAME_HISTORY_SIZE);
        TArray<f32> drawCallData;
        drawCallData.SetNumZeroed(OLO_FRAME_HISTORY_SIZE);
        TArray<f32> cpuTimeData;
        cpuTimeData.SetNumZeroed(OLO_FRAME_HISTORY_SIZE);
        TArray<f32> gpuTimeData;
        gpuTimeData.SetNumZeroed(OLO_FRAME_HISTORY_SIZE);

        for (u32 i = 0; i < OLO_FRAME_HISTORY_SIZE; ++i)
        {
            u32 index = (m_HistoryIndex + i) % OLO_FRAME_HISTORY_SIZE;
            frameTimeData[i] = (f32)m_FrameHistory[index].m_FrameTime;
            drawCallData[i] = (f32)m_FrameHistory[index].m_DrawCalls;
            cpuTimeData[i] = (f32)m_FrameHistory[index].m_CPUTime;
            gpuTimeData[i] = (f32)m_FrameHistory[index].m_GPUTime;
        }

        // Plot graphs
        ImGui::PlotLines("Frame Time (ms)", frameTimeData.GetData(), OLO_FRAME_HISTORY_SIZE, 0, nullptr, 0.0f, FLT_MAX, ImVec2(0, 80));
        ImGui::PlotLines("CPU Time (ms)", cpuTimeData.GetData(), OLO_FRAME_HISTORY_SIZE, 0, nullptr, 0.0f, FLT_MAX, ImVec2(0, 60));

        if (m_EnableGPUTiming)
        {
            ImGui::PlotLines("GPU Time (ms)", gpuTimeData.GetData(), OLO_FRAME_HISTORY_SIZE, 0, nullptr, 0.0f, FLT_MAX, ImVec2(0, 60));
        }

        ImGui::PlotLines("Draw Calls", drawCallData.GetData(), OLO_FRAME_HISTORY_SIZE, 0, nullptr, 0.0f, FLT_MAX, ImVec2(0, 60));
    }

    // The share of the frame the CPU must spend blocked on the frame fence
    // before that alone decides the verdict. Named because it is now used from
    // two branches — with and without a GPU measurement — and they must agree.
    static constexpr f64 kSignificantFenceWaitShare = 0.15;

    RendererProfiler::BottleneckInfo RendererProfiler::AnalyzeBottlenecks() const
    {
        BottleneckInfo info;

        const f64 frameTime = m_CurrentFrame.m_FrameTime;
        const f64 cpuTime = m_CurrentFrame.m_CPUTime; // fence waits already subtracted (EndFrame)
        const f64 gpuTime = m_CurrentFrame.m_GPUTime; // measured by GPUPassTimerPool, lags 1-3 frames

        if (frameTime <= 0.0)
        {
            info.m_Type = BottleneckInfo::Balanced;
            info.m_Confidence = 0.0f;
            info.m_Description = "No performance data available";
            return info;
        }

        // FENCE wait explicitly, rather than the combined `m_GPUWaitTime` this
        // used to read. The two are EQUAL on this path today and this is not a
        // bug fix — worth stating plainly, because the opposite is easy to
        // assume once the split exists.
        //
        // Why they are equal here: AnalyzeBottlenecks reads m_CurrentFrame, the
        // IN-PROGRESS frame. AddPostFrameGPUWaitTime (the SwapBuffers/vsync
        // stall) cannot land there — it is known only after EndFrame, so it is
        // accumulated into m_PendingPostFrameGPUWaitTime and patched into
        // m_PreviousFrame and the history slot at the next BeginFrame. So
        // m_CurrentFrame.m_PresentWaitTime is always 0 and
        // m_CurrentFrame.m_GPUWaitTime only ever holds fence time.
        //
        // The conflation IS real on the COMPLETED-frame surfaces, which is
        // where it was measured: olo_perf_snapshot reported gpuWaitMs 17.515
        // against presentWaitMs 17.485 on a Vulkan frame — and on Vulkan that
        // span is the frame's own recording (#691), not vsync, which is one
        // more reason the fence half is the only one a verdict may use. Those
        // read GetLastCompletedFrameData(), which is the patched one. Naming
        // the field here keeps this analysis correct if anyone ever folds the
        // present wait into the in-progress frame, and says which of the two
        // quantities the verdict is entitled to use.
        //
        // Declared up here because BOTH branches below need it: the one with a
        // GPU measurement and the one without.
        const f64 fenceShare = m_CurrentFrame.m_FenceWaitTime / frameTime;

        const auto formatShares = [&]
        {
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(1)
                << " (cpu " << cpuTime << " ms, gpu " << gpuTime
                << " ms, fenceWait " << m_CurrentFrame.m_FenceWaitTime
                << " ms, presentWait " << m_CurrentFrame.m_PresentWaitTime
                << " ms, frame " << frameTime << " ms)";
            return oss.str();
        };

        // Without a GPU time there is no CPU-vs-GPU UTILIZATION comparison to
        // make (#1337). The old code read the unmeasured frame's 0.0 as "the GPU
        // did nothing" and declared the frame CPU-bound with high confidence —
        // the most actively misleading verdict this analysis can produce,
        // because it sends a reader optimizing the wrong side.
        //
        // But the FENCE WAIT is still a measurement, and it still answers the
        // question on its own: the CPU finished its work and sat blocked until
        // the GPU caught up. That does not need a GPU timer. An earlier
        // revision of this change returned Balanced/0 here unconditionally and
        // threw that away, which traded one wrong answer for a different one.
        if (m_CurrentFrame.m_GPUTimeStatus != GpuTimingStatus::Valid)
        {
            if (fenceShare > kSignificantFenceWaitShare)
            {
                info.m_Type = BottleneckInfo::GPU_Bound;
                info.m_Confidence = (f32)std::min(0.6 + fenceShare, 1.0);
                info.m_Description = "CPU spends a large share of the frame blocked on GPU fences; the GPU time "
                                     "itself is unavailable (" +
                                     std::string(DescribeGpuTimingStatus(m_CurrentFrame.m_GPUTimeStatus)) + ")." +
                                     formatShares();
                return info;
            }
            info.m_Type = BottleneckInfo::Balanced;
            info.m_Confidence = 0.0f;
            info.m_Description = std::string("No GPU time for this frame — ") +
                                 std::string(DescribeGpuTimingStatus(m_CurrentFrame.m_GPUTimeStatus)) +
                                 ", and the fence wait is not large enough to decide on its own. "
                                 "CPU/GPU balance cannot be judged.";
            info.m_Recommendations.Add(
                "Check olo_perf_pass_timings: gpuResultsStatus says why the timings are missing.");
            return info;
        }

        const f64 cpuUtilization = cpuTime / frameTime;
        const f64 gpuUtilization = gpuTime / frameTime;

        // The explicit fence wait (glClientWaitSync on the frame-resource fence)
        // is the most direct signal: the CPU finished its work and sat blocked
        // until the GPU caught up.
        const bool significantWait = fenceShare > kSignificantFenceWaitShare;

        if (gpuTime <= 0.0)
        {
            // No GPU timer results yet (first frames, or timer unavailable).
            if (significantWait)
            {
                info.m_Type = BottleneckInfo::GPU_Bound;
                info.m_Confidence = (f32)std::min(0.6 + fenceShare, 1.0);
                info.m_Description = "CPU spends a large share of the frame blocked on GPU fences." + formatShares();
            }
            else if (frameTime > (1000.0 / m_TargetFrameRate) && cpuUtilization > 0.8)
            {
                info.m_Type = BottleneckInfo::CPU_Bound;
                info.m_Confidence = 0.6f;
                info.m_Description = "Frame time exceeds target and CPU accounts for most of it; no GPU timing data yet." + formatShares();
            }
            else
            {
                info.m_Type = BottleneckInfo::Balanced;
                info.m_Confidence = 0.3f;
                info.m_Description = "No GPU timing data yet; nothing indicates a bottleneck." + formatShares();
            }
            return info;
        }

        if (significantWait || (gpuUtilization > 0.8 && gpuTime > cpuTime))
        {
            info.m_Type = BottleneckInfo::GPU_Bound;
            info.m_Confidence = (f32)std::min(std::max(gpuUtilization, 0.6 + fenceShare), 1.0);
            info.m_Description = "GPU is the primary bottleneck." + formatShares();
            info.m_Recommendations = {
                "Optimize shader performance (fragment cost scales with resolution)",
                "Reduce texture resolution or use compression",
                "Implement level-of-detail (LOD) systems",
                "Use occlusion culling"
            };
        }
        else if (cpuUtilization > 0.8 && cpuTime > gpuTime)
        {
            info.m_Type = BottleneckInfo::CPU_Bound;
            info.m_Confidence = (f32)std::min(cpuUtilization, 1.0);
            info.m_Description = "CPU is the primary bottleneck." + formatShares();
            info.m_Recommendations = {
                "Reduce draw calls through batching",
                "Optimize culling algorithms",
                "Minimize state changes",
                "Use instanced rendering for similar objects"
            };
        }
        else
        {
            info.m_Type = BottleneckInfo::Balanced;
            info.m_Confidence = 0.8f;
            info.m_Description = "CPU and GPU utilization appears balanced." + formatShares();
        }

        return info;
    }

    f32 RendererProfiler::CalculateFrameRate() const
    {
        if (m_CurrentFrame.m_FrameTime <= 0.0)
            return 0.0f;
        return (f32)(1000.0 / m_CurrentFrame.m_FrameTime);
    }

    f32 RendererProfiler::CalculateAverageFrameTime() const
    {
        return (f32)m_Counters.at(MetricType::FrameTime).m_Average;
    }

    std::string_view RendererProfiler::GetMetricTypeName(MetricType type) const
    {
        switch (type)
        {
            case MetricType::FrameTime:
                return "Frame Time";
            case MetricType::CPUTime:
                return "CPU Time";
            case MetricType::GPUTime:
                return "GPU Time";
            case MetricType::GPUWaitTime:
                return "GPU Wait";
            case MetricType::DrawCalls:
                return "Draw Calls";
            case MetricType::StateChanges:
                return "State Changes";
            case MetricType::ShaderBinds:
                return "Shader Binds";
            case MetricType::TextureBinds:
                return "Texture Binds";
            case MetricType::BufferBinds:
                return "Buffer Binds";
            case MetricType::VerticesRendered:
                return "Vertices";
            case MetricType::TrianglesRendered:
                return "Triangles";
            case MetricType::CommandPackets:
                return "Command Packets";
            case MetricType::SortingTime:
                return "Sorting Time";
            case MetricType::CullingTime:
                return "Culling Time";
            case MetricType::InstancedDrawCalls:
                return "Instanced Draws";
            case MetricType::InstancesRendered:
                return "Instances";
            case MetricType::InstancesBatched:
                return "Instances Batched";
            default:
                return "Unknown";
        }
    }

    std::string_view RendererProfiler::GetMetricTypeUnit(MetricType type) const
    {
        switch (type)
        {
            case MetricType::FrameTime:
            case MetricType::CPUTime:
            case MetricType::GPUTime:
            case MetricType::GPUWaitTime:
            case MetricType::SortingTime:
            case MetricType::CullingTime:
                return "ms";
            default:
                return "";
        }
    }

    ImVec4 RendererProfiler::GetMetricTypeColor(MetricType type) const
    {
        switch (type)
        {
            case MetricType::FrameTime:
                return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            case MetricType::CPUTime:
                return ImVec4(0.2f, 0.8f, 0.2f, 1.0f);
            case MetricType::GPUTime:
                return ImVec4(0.8f, 0.2f, 0.2f, 1.0f);
            case MetricType::GPUWaitTime:
                return ImVec4(0.9f, 0.4f, 0.1f, 1.0f);
            case MetricType::DrawCalls:
                return ImVec4(0.2f, 0.6f, 0.8f, 1.0f);
            case MetricType::StateChanges:
                return ImVec4(0.8f, 0.6f, 0.2f, 1.0f);
            case MetricType::ShaderBinds:
                return ImVec4(0.8f, 0.2f, 0.8f, 1.0f);
            case MetricType::TextureBinds:
                return ImVec4(0.6f, 0.2f, 0.8f, 1.0f);
            case MetricType::BufferBinds:
                return ImVec4(0.2f, 0.8f, 0.8f, 1.0f);
            case MetricType::VerticesRendered:
                return ImVec4(0.6f, 0.8f, 0.2f, 1.0f);
            case MetricType::TrianglesRendered:
                return ImVec4(0.8f, 0.8f, 0.2f, 1.0f);
            case MetricType::CommandPackets:
                return ImVec4(0.4f, 0.6f, 0.8f, 1.0f);
            case MetricType::SortingTime:
                return ImVec4(0.8f, 0.4f, 0.6f, 1.0f);
            case MetricType::CullingTime:
                return ImVec4(0.6f, 0.8f, 0.4f, 1.0f);
            default:
                return ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
        }
    }

    bool RendererProfiler::ExportToCSV(const std::string& filePath) const
    {
        OLO_PROFILE_FUNCTION();

        try
        {
            std::ofstream file(filePath);
            if (!file.is_open())
                return false;

            // CSV header
            // GPUTimeStatus, FenceWaitTime and PresentWaitTime are columns of
            // their own (#1337): a GPUTime cell is a measurement only when its
            // status says so, and a GPUWaitTime that mixes fence and present
            // waits cannot be read as either.
            file << "Frame,FrameTime,CPUTime,GPUTime,GPUTimeStatus,GPUWaitTime,FenceWaitTime,PresentWaitTime,DrawCalls,StateChanges,ShaderBinds,TextureBinds,BufferBinds,Vertices,Triangles,CommandPackets,SortingTime,CullingTime\n";

            // Export frame history
            for (u32 i = 0; i < OLO_FRAME_HISTORY_SIZE; ++i)
            {
                u32 index = (m_HistoryIndex + i) % OLO_FRAME_HISTORY_SIZE;
                const FrameData& frame = m_FrameHistory[index];

                file << i << ","
                     << frame.m_FrameTime << ","
                     << frame.m_CPUTime << ","
                     << frame.m_GPUTime << ","
                     << ToString(frame.m_GPUTimeStatus) << ","
                     << frame.m_GPUWaitTime << ","
                     << frame.m_FenceWaitTime << ","
                     << frame.m_PresentWaitTime << ","
                     << frame.m_DrawCalls << ","
                     << frame.m_StateChanges << ","
                     << frame.m_ShaderBinds << ","
                     << frame.m_TextureBinds << ","
                     << frame.m_BufferBinds << ","
                     << frame.m_VerticesRendered << ","
                     << frame.m_TrianglesRendered << ","
                     << frame.m_CommandPackets << ","
                     << frame.m_SortingTime << ","
                     << frame.m_CullingTime << "\n";
            }

            file.close();
            OLO_CORE_INFO("Performance data exported to: {0}", filePath);
            return true;
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("Failed to export performance data: {0}", e.what());
            return false;
        }
    }

    bool RendererProfiler::IsHittingTargetFramerate(f32 targetFPS) const
    {
        f32 currentFPS = CalculateFrameRate();
        return currentFPS >= (targetFPS * 0.95f); // 5% tolerance
    }

    void RendererProfiler::PerformanceCounter::AddSample(f64 value)
    {
        m_Value = value;
        ++m_SampleCount;

        if (value < m_Min)
            m_Min = value;
        if (value > m_Max)
            m_Max = value;

        // Update running average
        m_Average = ((m_Average * (m_SampleCount - 1)) + value) / m_SampleCount;

        // Initialize history buffer on first use
        if (m_History.IsEmpty())
        {
            m_History.SetNumZeroed(OLO_HISTORY_SIZE, EAllowShrinking::No);
        }

        // Add to ring buffer history - O(1) operation
        m_History[m_HistoryIndex] = (f32)value;
        m_HistoryIndex = (m_HistoryIndex + 1) % OLO_HISTORY_SIZE;

        // Track how many valid samples we have (up to buffer size)
        if (m_HistoryCount < OLO_HISTORY_SIZE)
            ++m_HistoryCount;
    }
    void RendererProfiler::PerformanceCounter::Reset()
    {
        m_Value = 0.0;
        m_Min = DBL_MAX;
        m_Max = 0.0;
        m_Average = 0.0;
        m_SampleCount = 0;
        m_History.Reset();
        m_HistoryIndex = 0;
        m_HistoryCount = 0;
    }

    void RendererProfiler::PerformanceCounter::GetHistoryInOrder(TArray<f32>& outHistory) const
    {
        if (m_HistoryCount == 0)
        {
            outHistory.Reset();
            return;
        }

        outHistory.SetNum(static_cast<i32>(m_HistoryCount), EAllowShrinking::No);

        // Copy data in chronological order (oldest to newest)
        for (u32 i = 0; i < m_HistoryCount; ++i)
        {
            u32 sourceIndex;
            if (m_HistoryCount < OLO_HISTORY_SIZE)
            {
                // Buffer not yet full, data starts from index 0
                sourceIndex = i;
            }
            else
            {
                // Buffer is full, start from the oldest sample
                sourceIndex = (m_HistoryIndex + i) % OLO_HISTORY_SIZE;
            }
            outHistory[i] = m_History[sourceIndex];
        }
    }

    void RendererProfiler::FrameData::Reset()
    {
        m_FrameTime = 0.0;
        m_CPUTime = 0.0;
        m_GPUTime = 0.0;
        m_GPUTimeStatus = GpuTimingStatus::Unavailable;
        m_GPUTimeFrameId = 0;
        m_FenceWaitTime = 0.0;
        m_PresentWaitTime = 0.0;
        m_DrawCalls = 0;
        m_AnimatedSubmeshPackets = 0;
        m_CrowdMembersSubmitted = 0;
        m_CrowdInputBytes = 0;
        m_SkinnedBatchedCommands = 0;
        m_AnimatedSubmissionMs = 0.0;
        m_StateChanges = 0;
        m_ShaderBinds = 0;
        m_TextureBinds = 0;
        m_BufferBinds = 0;
        m_VerticesRendered = 0;
        m_TrianglesRendered = 0;
        m_CommandPackets = 0;
        m_SortingTime = 0.0;
        m_CullingTime = 0.0;
        m_InstancedDrawCalls = 0;
        m_InstancesRendered = 0;
        m_InstancesBatched = 0;
        m_GPUScene = {};
        m_GPUSceneLinkedDraws = 0;
        m_GPUSceneUnlinkedDraws = 0;
        m_GPUSceneConsumedDraws = 0;
        m_GPUSceneFallbackDraws = 0;
        m_ParallelRecording = {};
        m_AsyncCompute = {};
    }

    // ProfileScope implementation
    RendererProfiler::ProfileScope::ProfileScope(const std::string& name, MetricType type)
        : m_Name(name), m_Type(type)
    {
        m_StartTime = std::chrono::high_resolution_clock::now();
    }

    RendererProfiler::ProfileScope::~ProfileScope()
    {
        auto endTime = std::chrono::high_resolution_clock::now();
        f64 duration = std::chrono::duration<f64, std::milli>(endTime - m_StartTime).count();
        RendererProfiler::GetInstance().AddTimingSample(m_Name.ToStdString(), duration, m_Type);
    }

    // Frame Capture Implementation
    void RendererProfiler::CaptureFrame(const std::string& notes)
    {
        OLO_PROFILE_FUNCTION();

        // Don't capture if we're already capturing
        if (m_CapturingFrame)
        {
            OLO_CORE_WARN("RendererProfiler: Already capturing a frame, ignoring request");
            return;
        }

        CapturedFrame frame;
        frame.m_FrameNumber = m_FrameNumber;
        frame.m_Timestamp = std::chrono::duration<f64>(std::chrono::high_resolution_clock::now().time_since_epoch()).count();
        frame.m_FrameData = m_CurrentFrame;
        frame.m_Notes = notes;
        frame.m_BottleneckAnalysis = AnalyzeBottlenecks();

        // Add to captured frames (keep only last N frames)
        m_CapturedFrames.Add(frame);
        if (m_CapturedFrames.Num() > OLO_MAX_CAPTURED_FRAMES)
        {
            m_CapturedFrames.RemoveAt(0, 1, EAllowShrinking::No);
        }

        OLO_CORE_INFO("RendererProfiler: Captured frame {} - {}", frame.m_FrameNumber, notes);
    }

    void RendererProfiler::BeginRenderPass(const std::string& passName)
    {
        if (!m_CapturingFrame)
            return;

        RenderPassInfo passInfo;
        passInfo.m_Name = passName;
        passInfo.m_StartTime = std::chrono::duration<f64, std::milli>(
                                   std::chrono::high_resolution_clock::now() - m_FrameStartTime)
                                   .count();

        // If we have a current captured frame, add this pass to it
        if (!m_CapturedFrames.IsEmpty())
        {
            m_CapturedFrames.Last().m_RenderPasses.Add(passInfo);
            m_CurrentRenderPass = &m_CapturedFrames.Last().m_RenderPasses.Last();
        }

        OLO_CORE_TRACE("RendererProfiler: Begin render pass '{}'", passName);
    }

    void RendererProfiler::EndRenderPass()
    {
        if (!m_CapturingFrame || !m_CurrentRenderPass)
            return;

        f64 currentTime = std::chrono::duration<f64, std::milli>(
                              std::chrono::high_resolution_clock::now() - m_FrameStartTime)
                              .count();
        m_CurrentRenderPass->m_Duration = currentTime - m_CurrentRenderPass->m_StartTime;

        OLO_CORE_TRACE("RendererProfiler: End render pass '{}' ({}ms)",
                       m_CurrentRenderPass->m_Name.ToView(), m_CurrentRenderPass->m_Duration);

        m_CurrentRenderPass = nullptr;
    }

    void RendererProfiler::TrackDrawCall(const std::string& name, const std::string& shaderName,
                                         u32 vertexCount, u32 indexCount, f64 cpuTime, f64 gpuTime)
    {
        if (!m_CapturingFrame || !m_CurrentRenderPass)
            return;

        DrawCallInfo drawCall;
        drawCall.m_Name = name;
        drawCall.m_ShaderName = shaderName;
        drawCall.m_VertexCount = vertexCount;
        drawCall.m_IndexCount = indexCount;
        drawCall.m_CPUTime = cpuTime;
        drawCall.m_GPUTime = gpuTime;

        m_CurrentRenderPass->m_DrawCalls.Add(drawCall);
        ++m_CurrentRenderPass->m_DrawCallCount;

        OLO_CORE_TRACE("RendererProfiler: Tracked draw call '{}' with shader '{}' - {} verts, {} indices",
                       name, shaderName, vertexCount, indexCount);
    }

    void RendererProfiler::RecordInstancedDraw(u64 meshHandle, u32 vertexArrayID, u32 indexCount,
                                               u32 instanceCount, const i32* entityIDs, bool fromAutoBatching,
                                               const char* source)
    {
        OLO_CORE_ASSERT(s_RecordingStats || !RenderCommand::IsRecordingParallelItem(),
                        "Recording item has no profiler state");
        if (!m_RecordInstancedDraws)
            return;

        InstancedDrawRecord record;
        record.m_MeshHandle = meshHandle;
        record.m_VertexArrayID = vertexArrayID;
        record.m_IndexCount = indexCount;
        record.m_InstanceCount = instanceCount;
        record.m_FromAutoBatching = fromAutoBatching;
        if (source != nullptr && *source != '\0')
            record.m_Source = source;
        if (entityIDs && instanceCount > 0)
        {
            record.m_EntityIDs.Append(entityIDs, static_cast<i32>(instanceCount));
        }
        if (s_RecordingStats)
            s_RecordingStats->InstancedDraws.Add(std::move(record));
        else
            m_InstancedDrawRecords.Add(std::move(record));
    }

    FString RendererProfiler::CompareFrames(const CapturedFrame& frame1, const CapturedFrame& frame2) const
    {
        std::stringstream ss;

        ss << "Frame Comparison:\n";
        ss << "================\n\n";

        ss << "Frame " << frame1.m_FrameNumber << " vs Frame " << frame2.m_FrameNumber << "\n\n";

        // Frame time comparison
        f64 frameTimeDiff = frame2.m_FrameData.m_FrameTime - frame1.m_FrameData.m_FrameTime;
        ss << "Frame Time: " << frame1.m_FrameData.m_FrameTime << "ms -> "
           << frame2.m_FrameData.m_FrameTime << "ms ";
        if (frameTimeDiff > 0)
            ss << "(+" << frameTimeDiff << "ms SLOWER)\n";
        else
            ss << "(" << frameTimeDiff << "ms faster)\n";

        // Draw call comparison
        i32 drawCallDiff = (i32)frame2.m_FrameData.m_DrawCalls - (i32)frame1.m_FrameData.m_DrawCalls;
        ss << "Draw Calls: " << frame1.m_FrameData.m_DrawCalls << " -> "
           << frame2.m_FrameData.m_DrawCalls;
        if (drawCallDiff != 0)
            ss << " (" << (drawCallDiff > 0 ? "+" : "") << drawCallDiff << ")";
        ss << "\n";

        // Vertices comparison
        i32 vertexDiff = (i32)frame2.m_FrameData.m_VerticesRendered - (i32)frame1.m_FrameData.m_VerticesRendered;
        ss << "Vertices: " << frame1.m_FrameData.m_VerticesRendered << " -> "
           << frame2.m_FrameData.m_VerticesRendered;
        if (vertexDiff != 0)
            ss << " (" << (vertexDiff > 0 ? "+" : "") << vertexDiff << ")";
        ss << "\n";

        // Bottleneck analysis
        ss << "\nBottleneck Analysis:\n";
        ss << "Frame " << frame1.m_FrameNumber << ": " << frame1.m_BottleneckAnalysis.m_Description.ToView() << "\n";
        ss << "Frame " << frame2.m_FrameNumber << ": " << frame2.m_BottleneckAnalysis.m_Description.ToView() << "\n";

        return ss.str();
    }

    void RendererProfiler::RenderFrameCaptureTab()
    {
        ImGui::Text("Frame Capture & Analysis");
        ImGui::Separator();

        // Capture controls
        ImGui::Text("Current Frame: %u", m_FrameNumber);

        static char captureNotes[256] = "";
        ImGui::InputText("Notes", captureNotes, sizeof(captureNotes));
        ImGui::SameLine();

        if (ImGui::Button("Capture Current Frame"))
        {
            CaptureFrame(std::string(captureNotes));
            captureNotes[0] = '\0'; // Clear notes
        }

        ImGui::Separator();

        // Display captured frames
        ImGui::Text("Captured Frames: %d", m_CapturedFrames.Num());

        if (ImGui::Button("Clear All Captures"))
        {
            ClearCapturedFrames();
        }

        // Frame list
        if (!m_CapturedFrames.IsEmpty())
        {
            if (ImGui::BeginTable("CapturedFrames", 6, ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg))
            {
                ImGui::TableSetupColumn("Frame #", ImGuiTableColumnFlags_WidthFixed, 80.0f);
                ImGui::TableSetupColumn("Frame Time", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableSetupColumn("Draw Calls", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableSetupColumn("Vertices", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableSetupColumn("Bottleneck", ImGuiTableColumnFlags_WidthFixed, 120.0f);
                ImGui::TableSetupColumn("Notes", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();

                for (const auto& frame : m_CapturedFrames)
                {
                    ImGui::TableNextRow();

                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%u", frame.m_FrameNumber);

                    ImGui::TableSetColumnIndex(1);
                    // Color code frame times
                    if (frame.m_FrameData.m_FrameTime > 16.67f) // < 60 FPS
                        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%.2fms", frame.m_FrameData.m_FrameTime);
                    else if (frame.m_FrameData.m_FrameTime > 11.11f) // < 90 FPS
                        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "%.2fms", frame.m_FrameData.m_FrameTime);
                    else
                        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%.2fms", frame.m_FrameData.m_FrameTime);

                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%u", frame.m_FrameData.m_DrawCalls);

                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%u", frame.m_FrameData.m_VerticesRendered);

                    ImGui::TableSetColumnIndex(4);
                    switch (frame.m_BottleneckAnalysis.m_Type)
                    {
                        case BottleneckInfo::CPU_Bound:
                            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.6f, 1.0f), "CPU");
                            break;
                        case BottleneckInfo::GPU_Bound:
                            ImGui::TextColored(ImVec4(0.6f, 0.6f, 1.0f, 1.0f), "GPU");
                            break;
                        case BottleneckInfo::Memory_Bound:
                            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "Memory");
                            break;
                        case BottleneckInfo::IO_Bound:
                            ImGui::TextColored(ImVec4(0.8f, 0.4f, 1.0f, 1.0f), "I/O");
                            break;
                        default:
                            ImGui::TextColored(ImVec4(0.6f, 1.0f, 0.6f, 1.0f), "Balanced");
                            break;
                    }

                    ImGui::TableSetColumnIndex(5);
                    ImGui::Text("%s", *frame.m_Notes);
                }

                ImGui::EndTable();
            }
        }
        else
        {
            ImGui::Text("No frames captured yet. Use 'Capture Current Frame' to start analyzing.");
        }
    }

    void RendererProfiler::RenderFrameComparisonTab()
    {
        ImGui::Text("Frame Comparison Tool");
        ImGui::Separator();

        if (m_CapturedFrames.Num() < 2)
        {
            ImGui::Text("Capture at least 2 frames to enable comparison.");
            return;
        }

        static int selectedFrame1 = 0;
        static int selectedFrame2 = 1;

        // Frame selection
        ImGui::Text("Select frames to compare:");

        // Build frame list for combo boxes
        TArray<FString> frameNames;
        for (sizet i = 0; i < m_CapturedFrames.Num(); ++i)
        {
            const auto& frame = m_CapturedFrames[i];
            FString name = "Frame " + std::to_string(frame.m_FrameNumber) +
                           " (" + std::to_string(frame.m_FrameData.m_FrameTime) + "ms)";
            if (!frame.m_Notes.IsEmpty())
                name += " - " + frame.m_Notes;
            frameNames.Add(name);
        }

        // Convert to char* array for ImGui
        TArray<const char*> frameNamePtrs;
        for (const auto& name : frameNames)
            frameNamePtrs.Add(*name);

        ImGui::Combo("Frame 1", &selectedFrame1, frameNamePtrs.GetData(), (int)frameNamePtrs.Num());
        ImGui::Combo("Frame 2", &selectedFrame2, frameNamePtrs.GetData(), (int)frameNamePtrs.Num());

        if (selectedFrame1 >= 0 && selectedFrame1 < (int)m_CapturedFrames.Num() &&
            selectedFrame2 >= 0 && selectedFrame2 < (int)m_CapturedFrames.Num() &&
            selectedFrame1 != selectedFrame2)
        {
            const auto& frame1 = m_CapturedFrames[selectedFrame1];
            const auto& frame2 = m_CapturedFrames[selectedFrame2];

            ImGui::Separator();

            // Quick comparison metrics
            if (ImGui::BeginTable("FrameComparison", 3, ImGuiTableFlags_Borders))
            {
                ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthFixed, 120.0f);
                ImGui::TableSetupColumn("Frame 1", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableSetupColumn("Frame 2", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableHeadersRow();

                // Frame time
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("Frame Time");
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.2fms", frame1.m_FrameData.m_FrameTime);
                ImGui::TableSetColumnIndex(2);
                if (f64 frameTimeDiff = frame2.m_FrameData.m_FrameTime - frame1.m_FrameData.m_FrameTime; frameTimeDiff > 0.5f)
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%.2fms (+%.2f)", frame2.m_FrameData.m_FrameTime, frameTimeDiff);
                else if (frameTimeDiff < -0.5f)
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%.2fms (%.2f)", frame2.m_FrameData.m_FrameTime, frameTimeDiff);
                else
                    ImGui::Text("%.2fms", frame2.m_FrameData.m_FrameTime);

                // Draw calls
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("Draw Calls");
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%u", frame1.m_FrameData.m_DrawCalls);
                ImGui::TableSetColumnIndex(2);
                if (i32 drawCallDiff = (i32)frame2.m_FrameData.m_DrawCalls - (i32)frame1.m_FrameData.m_DrawCalls; drawCallDiff > 0)
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "%u (+%d)", frame2.m_FrameData.m_DrawCalls, drawCallDiff);
                else if (drawCallDiff < 0)
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%u (%d)", frame2.m_FrameData.m_DrawCalls, drawCallDiff);
                else
                    ImGui::Text("%u", frame2.m_FrameData.m_DrawCalls);

                // Vertices
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("Vertices");
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%u", frame1.m_FrameData.m_VerticesRendered);
                ImGui::TableSetColumnIndex(2);
                if (i32 vertexDiff = (i32)frame2.m_FrameData.m_VerticesRendered - (i32)frame1.m_FrameData.m_VerticesRendered; vertexDiff > 0)
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "%u (+%d)", frame2.m_FrameData.m_VerticesRendered, vertexDiff);
                else if (vertexDiff < 0)
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%u (%d)", frame2.m_FrameData.m_VerticesRendered, vertexDiff);
                else
                    ImGui::Text("%u", frame2.m_FrameData.m_VerticesRendered);

                ImGui::EndTable();
            }

            ImGui::Separator();

            // Detailed comparison text
            if (ImGui::Button("Generate Detailed Report"))
            {
                FString report = CompareFrames(frame1, frame2);
                // For now just log it, later we could show it in a popup or export it
                OLO_CORE_INFO("Frame Comparison Report:\n{}", report.ToView());
            }
        }
    }

    void RendererProfiler::RenderInstancedDrawsTab()
    {
        OLO_PROFILE_FUNCTION();

        ImGui::TextWrapped(
            "Per-frame breakdown of every glDrawElementsInstanced call: which "
            "mesh, how many instances, and which entity IDs collapsed into "
            "each call. Recording is opt-in (small CPU cost per draw); the "
            "list refreshes every frame while enabled.");
        ImGui::Spacing();

        if (bool recording = m_RecordInstancedDraws; ImGui::Checkbox("Record Instanced Draws", &recording))
        {
            m_RecordInstancedDraws = recording;
            if (!recording)
                m_InstancedDrawRecords.Reset();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(toggle to start/stop capturing this frame's instanced submissions)");

        ImGui::Separator();

        if (!m_RecordInstancedDraws)
        {
            ImGui::TextDisabled("Recording disabled — toggle on to start collecting per-call breakdowns.");
            return;
        }
        if (m_InstancedDrawRecords.IsEmpty())
        {
            ImGui::TextDisabled("No instanced draws recorded this frame yet.");
            return;
        }

        ImGui::Text("Recorded draws this frame: %d", m_InstancedDrawRecords.Num());

        // Aggregate stats so the user can see the ratio at a glance — and the
        // diagnostic-friendly version of these counters lives in the "Copy to
        // Clipboard" payload below for handoff to external analysis (LLMs,
        // bug reports, perf reviews).
        u32 totalInstances = 0;
        u32 autoBatchedCalls = 0;
        u32 autoBatchedInstances = 0;
        u32 shadowCalls = 0;
        u32 shadowInstances = 0;
        u32 gpuCullCalls = 0;
        u32 gpuCullInstances = 0;
        for (const auto& rec : m_InstancedDrawRecords)
        {
            totalInstances += rec.m_InstanceCount;
            if (rec.m_FromAutoBatching)
            {
                ++autoBatchedCalls;
                autoBatchedInstances += rec.m_InstanceCount;
            }
            if (rec.m_Source.ToView().rfind("Shadow", 0) == 0)
            {
                ++shadowCalls;
                shadowInstances += rec.m_InstanceCount;
            }
            else if (rec.m_Source.ToView().find("GPU cull") != std::string::npos)
            {
                ++gpuCullCalls;
                gpuCullInstances += rec.m_InstanceCount;
            }
            else
            {
                // No additional handling required.
            }
        }
        ImGui::Text("Total instances across these draws: %u", totalInstances);
        ImGui::Text("Auto-batched: %u calls / %u instances    Explicit InstancedMeshComponent: %u calls / %u instances",
                    autoBatchedCalls, autoBatchedInstances,
                    static_cast<u32>(m_InstancedDrawRecords.Num()) - autoBatchedCalls,
                    totalInstances - autoBatchedInstances);
        // Per-pipeline breakdown — surfaces shadow / GPU-cull contributions
        // that previously hid because both ran outside the regular
        // CommandDispatch::DrawMeshInstanced hook.
        if (shadowCalls > 0 || gpuCullCalls > 0)
        {
            ImGui::Text("    Shadow: %u calls / %u instances    GPU-cull: %u calls / %u instances",
                        shadowCalls, shadowInstances, gpuCullCalls, gpuCullInstances);
        }

        // Diagnostic text-dump — copies a structured report to the system
        // clipboard. Designed to be pasted into a chat / issue / log so
        // anyone reading (including an LLM helper) can analyze the breakdown
        // without screenshots. Format is stable so future tools can parse it.
        if (ImGui::Button("Copy Frame Report to Clipboard"))
        {
            std::ostringstream report;
            const auto& frame = m_CurrentFrame;
            report << "=== OloEngine Renderer Profiler — Frame " << m_FrameNumber << " ===\n";
            report << "Frame Time:  " << std::fixed << std::setprecision(2) << frame.m_FrameTime << " ms\n";
            report << "CPU Time:    " << frame.m_CPUTime << " ms\n";
            report << "Draw Calls:  " << frame.m_DrawCalls << "  (of which instanced: " << frame.m_InstancedDrawCalls << ")\n";
            report << "Instances:   " << frame.m_InstancesRendered << "  (batched savings: " << frame.m_InstancesBatched << ")\n";
            report << "State Changes: " << frame.m_StateChanges << "\n";
            report << "Vertices:    " << frame.m_VerticesRendered << "\n";
            report << "Triangles:   " << frame.m_TrianglesRendered << "\n";
            report << "Shader/Tex/Buf binds: " << frame.m_ShaderBinds << " / "
                   << frame.m_TextureBinds << " / " << frame.m_BufferBinds << "\n";
            report << "\n--- Instanced Draws (" << m_InstancedDrawRecords.Num() << ") ---\n";
            for (sizet i = 0; i < m_InstancedDrawRecords.Num(); ++i)
            {
                const auto& rec = m_InstancedDrawRecords[i];
                report << "[" << i << "] (" << rec.m_Source.ToView() << ") MeshHandle=" << rec.m_MeshHandle
                       << " VAO=" << rec.m_VertexArrayID
                       << " IndexCount=" << rec.m_IndexCount
                       << " Instances=" << rec.m_InstanceCount
                       << (rec.m_FromAutoBatching ? " [auto-batched]" : " [explicit]")
                       << "\n";
                if (!rec.m_EntityIDs.IsEmpty())
                {
                    report << "    EntityIDs (" << rec.m_EntityIDs.Num() << "): ";
                    constexpr sizet kMaxIDs = 64;
                    const sizet shown = std::min<sizet>(kMaxIDs, rec.m_EntityIDs.Num());
                    for (sizet k = 0; k < shown; ++k)
                    {
                        if (k > 0)
                            report << ", ";
                        report << rec.m_EntityIDs[k];
                    }
                    if (rec.m_EntityIDs.Num() > shown)
                        report << ", ... (+" << (rec.m_EntityIDs.Num() - shown) << " more)";
                    report << "\n";
                }
            }
            report << "=== end ===\n";
            ImGui::SetClipboardText(report.str().c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(structured text dump for sharing / external analysis)");
        ImGui::Spacing();

        if (ImGui::BeginTable("InstancedDraws", 6,
                              ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("Source");
            ImGui::TableSetupColumn("Mesh Handle");
            ImGui::TableSetupColumn("VAO");
            ImGui::TableSetupColumn("Instances");
            ImGui::TableSetupColumn("Entity IDs");
            ImGui::TableHeadersRow();

            for (sizet i = 0; i < m_InstancedDrawRecords.Num(); ++i)
            {
                const auto& rec = m_InstancedDrawRecords[i];
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(i));

                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%zu", i);

                // Source column. Tint shadow draws so they're visually
                // distinct from scene draws when both fire in the same
                // frame — at a glance "everything CSM-tagged is cyan,
                // everything Scene-tagged is white".
                ImGui::TableSetColumnIndex(1);
                if (rec.m_Source.ToView().rfind("Shadow", 0) == 0)
                    ImGui::TextColored(ImVec4(0.5f, 0.8f, 1.0f, 1.0f), "%s", *rec.m_Source);
                else if (rec.m_Source.ToView().find("GPU cull") != std::string::npos)
                    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", *rec.m_Source);
                else
                    ImGui::TextUnformatted(*rec.m_Source);

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%llu", static_cast<unsigned long long>(rec.m_MeshHandle));

                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%u", rec.m_VertexArrayID);

                ImGui::TableSetColumnIndex(4);
                if (rec.m_FromAutoBatching)
                    ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "%u (batched)", rec.m_InstanceCount);
                else
                    ImGui::Text("%u", rec.m_InstanceCount);

                ImGui::TableSetColumnIndex(5);
                if (rec.m_EntityIDs.IsEmpty())
                {
                    ImGui::TextDisabled("(no entity-ID stream)");
                }
                else if (rec.m_FromAutoBatching)
                {
                    // Auto-batched: list the contributing entity IDs. Inline
                    // for small batches, collapsible TreeNode for large ones.
                    if (rec.m_EntityIDs.Num() <= 8)
                    {
                        FString ids;
                        ids.Reserve(rec.m_EntityIDs.Num() * 6);
                        for (sizet k = 0; k < rec.m_EntityIDs.Num(); ++k)
                        {
                            if (k > 0)
                                ids += ", ";
                            ids += std::string_view(std::to_string(rec.m_EntityIDs[k]));
                        }
                        ImGui::TextUnformatted(*ids);
                    }
                    else
                    {
                        if (ImGui::TreeNode("entity-ids", "%d entity IDs (click to expand)", rec.m_EntityIDs.Num()))
                        {
                            // Render in rows of 10 for readability
                            FString row;
                            row.Reserve(80);
                            for (sizet k = 0; k < rec.m_EntityIDs.Num(); ++k)
                            {
                                if (!row.IsEmpty())
                                    row += ", ";
                                row += std::string_view(std::to_string(rec.m_EntityIDs[k]));
                                if (((k + 1) % 10) == 0)
                                {
                                    ImGui::TextUnformatted(*row);
                                    row.Reset();
                                }
                            }
                            if (!row.IsEmpty())
                                ImGui::TextUnformatted(*row);
                            ImGui::TreePop();
                        }
                    }
                }
                else
                {
                    // Explicit InstancedMeshComponent: per-instance IDs are the
                    // values the author set on InstanceData.EntityID. Distinct
                    // from auto-batched because the source is a single entity.
                    ImGui::TextDisabled("InstancedMeshComponent (%d per-instance IDs)", rec.m_EntityIDs.Num());
                }

                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }
} // namespace OloEngine
