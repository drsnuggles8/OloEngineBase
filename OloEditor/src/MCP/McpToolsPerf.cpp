#include "OloEnginePCH.h"
#include "MCP/McpToolsCommon.h"
#include "MCP/McpEditorLiveness.h"
#include "MCP/McpFrameCaptureWait.h"
#include "MCP/McpSchemaBuilder.h"
#include "MCP/McpCpuScopes.h"
#include "MCP/McpFrameHistory.h"
#include "MCP/McpMemoryBudget.h"
#include "MCP/McpPassTimings.h"
#include "MCP/McpPipelineReadiness.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Renderer/Debug/CapturedFrameData.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RenderGraphDebugRuntime.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReportJson.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"

#include <algorithm>
#include <memory>
#include <cmath>
#include <string>
#include <vector>

// Performance MCP tools: olo_memory_report, olo_memory_budget_set and the olo_perf_* family (snapshot,
// bottlenecks, frame history, frame capture, per-pass GPU timings, CPU scopes).
// Split out of the McpTools.cpp monolith (issue #357).

namespace OloEngine::MCP
{
    namespace
    {
        // ---- olo_memory_report (main-marshaled) -------------------------------
        // The physical-allocation-aware report (#1342). Built on the main thread:
        // the capacity reporters read render-thread state (the transient pool, the
        // G-buffer, the groom pass), which the tracker's own mutex does not guard.
        // Server computes everything; raw allocations never leave the process.
        ToolResult Handle_MemoryReport(IAutomationHost& host, const Json& args)
        {
            // Optional drill-down: the largest live allocations of one owner row.
            std::string drillOwner;
            if (args.contains("owner") && args["owner"].is_string())
                drillOwner = args["owner"].get<std::string>();
            u32 drillLimit = 20;
            if (args.contains("limit") && args["limit"].is_number_integer())
                drillLimit = static_cast<u32>(std::clamp<long long>(args["limit"].get<long long>(), 1, 200));

            Json j = host.MarshalRead([drillOwner, drillLimit]() -> Json
                                      {
                using RT = RendererMemoryTracker::ResourceType;
                static constexpr std::array<std::pair<RT, const char*>, 12> kTypes = { {
                    { RT::VertexBuffer, "VertexBuffer" },
                    { RT::IndexBuffer, "IndexBuffer" },
                    { RT::UniformBuffer, "UniformBuffer" },
                    { RT::StorageBuffer, "StorageBuffer" },
                    { RT::Texture2D, "Texture2D" },
                    { RT::TextureCubemap, "TextureCubemap" },
                    { RT::Framebuffer, "Framebuffer" },
                    { RT::Shader, "Shader" },
                    { RT::RenderTarget, "RenderTarget" },
                    { RT::CommandBuffer, "CommandBuffer" },
                    { RT::AccelerationStructure, "AccelerationStructure" },
                    { RT::Other, "Other" },
                } };
                static_assert(kTypes.size() == static_cast<sizet>(RT::COUNT), "olo_memory_report must name every ResourceType");

                auto& tracker = RendererMemoryTracker::GetInstance();
                Json out = RendererMemoryReportToJson(tracker.BuildReport());

                // Live physical bytes per resource type, CPU and GPU bookings together (the
                // editor's table); the gpu/cpu objects above are the ones that keep them apart.
                Json byType = Json::array();
                for (const auto& [type, name] : kTypes)
                {
                    const sizet bytes = tracker.GetMemoryUsage(type);
                    const u32 count = tracker.GetAllocationCount(type);
                    if (bytes == 0 && count == 0)
                        continue;
                    byType.push_back(Json{ { "type", name }, { "bytes", static_cast<u64>(bytes) }, { "count", count } });
                }
                out["byType"] = std::move(byType);
                // An AGE count, not a leak verdict: every persistent resource passes the threshold.
                // The leak signal is the [Teardown] survivor line at renderer shutdown (#1342).
                out["longLivedAllocations"] = Json{ { "thresholdSeconds", tracker.GetLeakDetectionThresholdSeconds() },
                                                    { "count", static_cast<int>(tracker.DetectLeaks().Num()) } };
                if (!drillOwner.empty())
                {
                    const auto allocations = tracker.GetLargestAllocations(drillOwner, drillLimit);
                    if (!allocations)
                    {
                        // Said, not an empty list: a misspelt owner must not read as one with no bytes.
                        out["ownerDetail"] = Json{ { "owner", drillOwner },
                                                   { "known", false },
                                                   { "error", "no owner by this name has booked an allocation; see owners[]" } };
                        return out;
                    }
                    Json largest = Json::array();
                    for (const auto& info : *allocations)
                    {
                        largest.push_back(Json{ { "name", info.m_Name.ToStdString() },
                                                { "bytes", static_cast<u64>(info.m_Size) },
                                                { "domain", info.m_IsGPU ? "gpu" : "cpu" },
                                                { "kind", info.IsAlias() ? "alias" : ToString(info.m_SizeSource) },
                                                { "lifetime", ToString(info.m_Lifetime) },
                                                { "source", info.m_File.ToStdString() + ":" + std::to_string(info.m_Line) } });
                    }
                    out["ownerDetail"] = Json{ { "owner", drillOwner }, { "known", true }, { "largest", std::move(largest) } };
                }
                return out; });
            return ToolResult::Structured(j);
        }

        // ---- olo_memory_budget_set (main-marshaled; runtime state only) -------
        // The pressure-injection seam of memory admission (#1343). The override is
        // written on the main thread, where the governor reads it once per frame;
        // the reply's admission block is the same JSON olo_memory_report emits.
        ToolResult Handle_MemoryBudgetSet(IAutomationHost& host, const Json& args)
        {
            MemoryBudget::Args parsed;
            if (const auto error = MemoryBudget::ParseArgs(args, parsed))
                return ToolResult::Error(*error);

            Json j = host.MarshalRead([parsed]() -> Json
                                      {
                Renderer3D::SetMemoryBudgetOverride(parsed.OverrideBytes);

                RendererMemoryReport report;
                if (MemoryAdmissionSnapshot admission; Renderer3D::ReportMemoryAdmission(admission))
                    report.Admission = std::move(admission);
                Json summary = RendererMemorySummaryToJson(report);
                return MemoryBudget::BuildResponse(Renderer3D::GetMemoryBudgetOverride(), std::move(summary["admission"])); });
            return ToolResult::Structured(j);
        }

        const char* BottleneckTypeName(RendererProfiler::BottleneckInfo::Type type)
        {
            switch (type)
            {
                case RendererProfiler::BottleneckInfo::CPU_Bound:
                    return "CPU";
                case RendererProfiler::BottleneckInfo::GPU_Bound:
                    return "GPU";
                case RendererProfiler::BottleneckInfo::Memory_Bound:
                    return "Memory";
                case RendererProfiler::BottleneckInfo::IO_Bound:
                    return "IO";
                case RendererProfiler::BottleneckInfo::Balanced:
                    return "Balanced";
            }
            return "Unknown";
        }

        // ---- olo_perf_snapshot (main-marshaled; profiler has no mutex) ----------
        ToolResult Handle_PerfSnapshot(IAutomationHost& host, const Json& args)
        {
            // Reading the crowd's culled counts waits for the GPU: only on request.
            const bool readCrowd = args.contains("crowd") && args["crowd"].is_boolean() && args["crowd"].get<bool>();
            Json j = host.MarshalRead([&host, readCrowd]() -> Json
                                      {
                // GetLastCompletedFrameData(), not GetCurrentFrameData(): the
                // latter's FrameTime is only a live estimate carried over
                // from the previous frame, while CPUTime/GPUTime describe the
                // in-progress frame — mixing them could read as cpuMs >
                // frameTimeMs whenever frame times swing (#519). The
                // "completed" snapshot keeps every field describing the same
                // finished frame, at the cost of up to one frame of latency.
                const RendererProfiler::FrameData& f = RendererProfiler::GetInstance().GetLastCompletedFrameData();
                Json o;
                o["fps"] = f.m_FrameTime > 0.0 ? Round2(1000.0 / f.m_FrameTime) : 0.0;
                o["frameTimeMs"] = Round2(f.m_FrameTime);
                o["renderFrameNumber"] = RendererProfiler::GetInstance().GetLastCompletedFrameNumber();
                o["renderFrameGeneration"] = RendererProfiler::GetInstance().GetFrameHistoryGeneration();
                o["cpuMs"] = Round2(f.m_CPUTime);
                // The number AND its validity (#1337). A frame the timer pool
                // could not measure reaches here as null with a reason, never
                // as 0.00 ms of GPU work, which reads as the fastest frame of
                // the session.
                if (f.m_GPUTimeStatus == GpuTimingStatus::Valid)
                {
                    o["gpuMs"] = Round2(f.m_GPUTime);
                }
                else
                {
                    o["gpuMs"] = nullptr;
                }
                o["gpuStatus"] = std::string(ToString(f.m_GPUTimeStatus));
                o["gpuWaitMs"] = Round2(f.m_GPUWaitTime);
                // Split by cause. A fence wait means the GPU is behind. The
                // "present" half is the SwapBuffers span: a real vsync/present
                // wait on OpenGL, but on Vulkan the backend records and submits
                // the frame INSIDE SwapBuffers (#691), so there it contains the
                // frame's render work and is not a pacing signal.
                o["fenceWaitMs"] = Round2(f.m_FenceWaitTime);
                o["presentWaitMs"] = Round2(f.m_PresentWaitTime);
                o["drawCalls"] = f.m_DrawCalls;
                o["instancedDrawCalls"] = f.m_InstancedDrawCalls;
                o["instancesRendered"] = f.m_InstancesRendered;
                o["instancesBatched"] = f.m_InstancesBatched;
                o["triangles"] = f.m_TrianglesRendered;
                o["vertices"] = f.m_VerticesRendered;
                o["stateChanges"] = f.m_StateChanges;
                o["shaderBinds"] = f.m_ShaderBinds;
                o["textureBinds"] = f.m_TextureBinds;
                o["commandPackets"] = f.m_CommandPackets;
                o["sortingMs"] = Round2(f.m_SortingTime);
                o["cullingMs"] = Round2(f.m_CullingTime);
                // The CPU side of animated draws, apart from the GPU time above
                // (#1863): crowd members submitted, and the CPU time spent
                // submitting crowds and other skinned meshes. On request, the
                // crowd's visibility per LOD tier, read back from this frame's
                // GPU culling (a synchronous readback).
                o["crowdMembersSubmitted"] = f.m_CrowdMembersSubmitted;
                o["animatedSubmissionMs"] = CpuScopes::Round3(f.m_AnimatedSubmissionMs);
                if (readCrowd && host.Context().GetActiveScene)
                {
                    if (const auto active = host.Context().GetActiveScene())
                    {
                        const CrowdVisibilityCounts crowd = active->ReadCrowdVisibilityCounts();
                        o["crowdVisible"] = Json{ { "members", crowd.Members },
                                                  { "near", crowd.Visible[0] },
                                                  { "mid", crowd.Visible[1] },
                                                  { "far", crowd.Visible[2] } };
                    }
                }
                // The ACTUAL scene render resolution (SceneColor active viewport), so a
                // reading taken at the wrong resolution is self-evident — e.g. the
                // render graph silently left at window size while a viewport
                // override claims 1920x1080 (#316), or FSR rendering below display
                // res. Omitted when no render graph is live (2D mode / no frame).
                if (const Ref<Framebuffer> sceneFB = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor))
                {
                    o["renderWidth"] = sceneFB->GetActiveViewportWidth();
                    o["renderHeight"] = sceneFB->GetActiveViewportHeight();
                }
                // The DISPLAY resolution beside the render one (#1337 criterion
                // 4). They differ whenever the render scale is not 1.0, and a
                // measurement compared across two runs at different scales is
                // not a comparison at all. Both are reported so the reader does
                // not have to infer one from the other.
                if (const Ref<RenderGraph>& graph = RenderGraphDebugRuntime::GetActiveGraph())
                {
                    o["displayWidth"] = graph->GetPhysicalWidth();
                    o["displayHeight"] = graph->GetPhysicalHeight();
                    o["renderScale"] = Round2(static_cast<f64>(graph->GetEffectiveRenderScale()));
                }
                // Is the editor actually running frames at all (issue #607)? Every
                // number above describes the last COMPLETED frame, which may be
                // arbitrarily old: a minimized editor parks the loop entirely and each
                // of these counters then reports, perfectly truthfully, on a frame from
                // minutes ago. This block is what makes that visible — and it is here,
                // on the cheapest and most-called tool, so "is the loop ticking?" is one
                // call rather than a cross-tool inference.
                if (host.Context().GetEditorLiveness)
                {
                    const McpEditorLiveness liveness = host.Context().GetEditorLiveness();
                    o["liveness"] = EditorLiveness::ToJson(liveness);
                }
                return o; });
            return ToolResult::Structured(j);
        }

        // ---- olo_perf_bottlenecks (main-marshaled) -----------------------------
        ToolResult Handle_PerfBottlenecks(IAutomationHost& host, const Json& /*args*/)
        {
            Json j = host.MarshalRead([]() -> Json
                                      {
                const RendererProfiler::BottleneckInfo b = RendererProfiler::GetInstance().AnalyzeBottlenecks();
                Json o;
                o["bottleneck"] = BottleneckTypeName(b.m_Type);
                o["confidence"] = Round2(b.m_Confidence);
                o["detail"] = b.m_Description.ToStdString();
                o["recommendations"] = Json::array();
                for (const auto& recommendation : b.m_Recommendations)
                    o["recommendations"].push_back(recommendation.ToStdString());
                return o; });
            return ToolResult::Structured(j);
        }

        // ---- olo_perf_frame_history (main-marshaled; server downsamples) -------
        ToolResult Handle_PerfFrameHistory(IAutomationHost& host, const Json& args)
        {
            int points = 60;
            if (args.contains("points") && args["points"].is_number_integer())
                points = static_cast<int>(std::clamp<long long>(args["points"].get<long long>(), 1, 300));
            int worst = 0;
            if (args.contains("worst") && args["worst"].is_number_integer())
                worst = static_cast<int>(std::clamp<long long>(args["worst"].get<long long>(), 0, 64));
            // EVERY frame, unsampled, each with its time split (#1533 E1): the raw
            // data a p95 claim rests on, which the percentiles alone do not show.
            const bool raw = args.contains("raw") && args["raw"].is_boolean() && args["raw"].get<bool>();

            Json j = host.MarshalRead([points, worst, raw]() -> Json
                                      {
                const TArray<RendererProfiler::FrameData> hist = RendererProfiler::GetInstance().GetFrameHistoryCopy();
                Json series = Json::array();
                const std::size_t n = static_cast<sizet>(hist.Num());
                if (n > 0)
                {
                    // Ceiling division so we emit at most `points` samples (floor
                    // division would over-stride and return more than requested).
                    const auto p = static_cast<std::size_t>(points);
                    const std::size_t step = raw ? 1u : std::max<std::size_t>(1, (n + p - 1) / p);
                    for (std::size_t i = 0; i < n; i += step)
                    {
                        const auto& f = hist[i];
                        Json sample{ { "frameTimeMs", Round2(f.m_FrameTime) },
                                     { "fps", f.m_FrameTime > 0.0 ? Round2(1000.0 / f.m_FrameTime) : 0.0 },
                                     { "drawCalls", f.m_DrawCalls } };
                        if (raw)
                        {
                            sample["cpuMs"] = Round2(f.m_CPUTime);
                            sample["gpuMs"] = Round2(f.m_GPUTime);
                            sample["fenceWaitMs"] = Round2(f.m_FenceWaitTime);
                            sample["presentWaitMs"] = Round2(f.m_PresentWaitTime);
                        }
                        series.push_back(std::move(sample));
                    }
                }
                // The percentiles over EVERY frame in the ring, never over the
                // downsampled series: a stride hides exactly the spikes a p95 is
                // for (#1533 E1). Frames with no time yet (a ring still filling)
                // are left out rather than counted as free.
                std::vector<f64> times;
                times.reserve(n);
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (hist[i].m_FrameTime > 0.0)
                        times.push_back(hist[i].m_FrameTime);
                }
                Json stats = Json::object();
                stats["frames"] = static_cast<u64>(times.size());
                if (!times.empty())
                {
                    std::sort(times.begin(), times.end());
                    const auto at = [&times](f64 q)
                    {
                        // Nearest rank: the smallest time with at least q of the frames at or below it.
                        const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<f64>(times.size())));
                        return times[std::clamp<std::size_t>(rank, 1, times.size()) - 1];
                    };
                    f64 sum = 0.0;
                    for (const f64 t : times)
                        sum += t;
                    stats["meanMs"] = Round2(sum / static_cast<f64>(times.size()));
                    stats["p50Ms"] = Round2(at(0.50));
                    stats["p95Ms"] = Round2(at(0.95));
                    stats["p99Ms"] = Round2(at(0.99));
                    stats["maxMs"] = Round2(times.back());
                }
                // THE SLOWEST FRAMES, whole (#1533; MCP/McpFrameHistory.h): each with
                // its ring position, oldest first, and its time split.
                Json slowest = Json::array();
                if (worst > 0 && n > 0)
                {
                    std::vector<FrameHistory::FrameSample> samples(n);
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        const auto& f = hist[i];
                        samples[i] = { f.m_FrameTime, f.m_CPUTime, f.m_GPUTime, f.m_FenceWaitTime, f.m_PresentWaitTime,
                                       f.m_GPUWaitTime, f.m_DrawCalls };
                    }
                    for (const std::size_t i : FrameHistory::SlowestFrames(samples, static_cast<std::size_t>(worst)))
                    {
                        const auto& f = samples[i];
                        slowest.push_back(Json{ { "ringIndex", static_cast<u64>(i) },
                                                { "frameTimeMs", Round2(f.FrameTimeMs) },
                                                { "cpuMs", Round2(f.CpuMs) },
                                                { "gpuMs", Round2(f.GpuMs) },
                                                { "fenceWaitMs", Round2(f.FenceWaitMs) },
                                                { "presentWaitMs", Round2(f.PresentWaitMs) },
                                                { "gpuWaitMs", Round2(f.GpuWaitMs) },
                                                { "drawCalls", f.DrawCalls } });
                    }
                }
                Json out{ { "totalFrames", static_cast<u64>(n) },
                          { "renderFrameGeneration", RendererProfiler::GetInstance().GetFrameHistoryGeneration() },
                          { "returned", static_cast<int>(series.size()) },
                          { "series", std::move(series) },
                          { "stats", std::move(stats) } };
                if (worst > 0)
                    out["worst"] = std::move(slowest);
                return out; });
            return ToolResult::Structured(j);
        }

        // ---- olo_perf_capture_frame (main-marshaled) ---------------------------
        ToolResult Handle_PerfCaptureFrame(IAutomationHost& host, const Json& args)
        {
            int topK = 10;
            if (args.contains("topK") && args["topK"].is_number_integer())
                topK = static_cast<int>(std::clamp<long long>(args["topK"].get<long long>(), 1, 50));

            // Arm a one-frame capture and wait for it; a timeout or a cancel
            // withdraws it again, so it cannot fire on a later frame (#1504).
            const FrameCaptureWaitResult wait = CaptureOneFrame(host);
            if (!wait.Captured())
                return ToolResult::Error(wait.ErrorMessage());

            const CapturedFrameData& cap = wait.Frames.Last();
            Json o;
            o["frameNumber"] = cap.FrameNumber;
            o["stats"] = Json{ { "drawCalls", cap.Stats.DrawCalls },
                               { "totalCommands", cap.Stats.TotalCommands },
                               { "batchedCommands", cap.Stats.BatchedCommands },
                               { "stateChanges", cap.Stats.StateChanges },
                               { "shaderBinds", cap.Stats.ShaderBinds },
                               { "textureBinds", cap.Stats.TextureBinds },
                               { "sortMs", Round2(cap.Stats.SortTimeMs) },
                               { "batchMs", Round2(cap.Stats.BatchTimeMs) },
                               { "executeMs", Round2(cap.Stats.ExecuteTimeMs) },
                               { "totalMs", Round2(cap.Stats.TotalFrameTimeMs) } };

            // Top-K draw commands by GPU time (post-batch = what actually executed).
            std::vector<const CapturedCommandData*> draws;
            for (const auto& cmd : cap.SourcePass().PostBatchCommands)
            {
                if (cmd.IsDrawCommand())
                    draws.push_back(&cmd);
            }
            std::sort(draws.begin(), draws.end(),
                      [](const CapturedCommandData* a, const CapturedCommandData* b)
                      { return a->GetGpuTimeMs() > b->GetGpuTimeMs(); });

            Json topDraws = Json::array();
            for (std::size_t i = 0; i < draws.size() && i < static_cast<std::size_t>(topK); ++i)
            {
                topDraws.push_back(Json{ { "name", draws[i]->GetDebugName().ToStdString() },
                                         { "type", draws[i]->GetCommandTypeString() },
                                         { "gpuMs", Round2(draws[i]->GetGpuTimeMs()) } });
            }
            o["topDrawCalls"] = std::move(topDraws);
            o["note"] = "Captured from the scene render command bucket (post-batch). GPU times come from the "
                        "renderer's timer-query pool. For the per-command / per-stage structural breakdown "
                        "(command list, draw keys, sort/batch analysis), use olo_render_frame_breakdown.";
            return ToolResult::Structured(o);
        }

        // McpPassTimings.h duplicates the pool's slot count as a Jolt/engine-free
        // constant so it stays unit-testable without pulling in GPUPassTimerPool.h;
        // pin the two together here — where both are in scope — so a future ring
        // resize fails the build instead of silently desyncing the staleness flag.
        static_assert(PassTimings::kGpuResultsStaleThreshold == GPUPassTimerPool::kSlotCount,
                      "olo_perf_pass_timings staleness threshold is out of sync with GPUPassTimerPool's slot count");

        // ---- olo_perf_pass_timings (main-marshaled) -----------------------------
        // Per-render-graph-pass GPU/CPU times: GPU from the always-on
        // GPUPassTimerPool (GL_TIMESTAMP pairs around each executed pass, resolved
        // 1-3 frames after issue), CPU from the live graph's last execution
        // timings, frame totals from the profiler. Shaping lives in the pure
        // McpPassTimings.h so it unit-tests without this TU.
        ToolResult Handle_PerfPassTimings(IAutomationHost& host, const Json& /*args*/)
        {
            Json j = host.MarshalRead([]() -> Json
                                      {
                const auto& pool = GPUPassTimerPool::GetInstance();

                // ONE snapshot, so the pass list, the frame identity and the age
                // all describe the same frame. Reading them through separate
                // calls could pair a pass list with an age from the next one.
                const GPUPassTimerPool::FrameTimings gpuFrame = pool.GetLastFrameTimings();

                std::vector<PassTimings::GpuPassEntry> gpuPasses;
                gpuPasses.reserve(static_cast<sizet>(gpuFrame.Passes.Num()));
                for (const auto& timing : gpuFrame.Passes)
                    gpuPasses.push_back(PassTimings::GpuPassEntry{ timing.Name.ToStdString(), timing.Sample,
                                                                   timing.IsSubPass, timing.ParentName.ToStdString(),
                                                                   timing.BeginMs, timing.EndMs, timing.HasOffsets,
                                                                   timing.Queue, timing.AsyncBatch });

                std::vector<PassTimings::CpuPassEntry> cpuPasses;
                if (const Ref<RenderGraph>& graph = RenderGraphDebugRuntime::GetActiveGraph())
                {
                    for (const auto& timing : graph->GetLastExecutionTimings())
                        cpuPasses.push_back(PassTimings::CpuPassEntry{ timing.NodeName.ToStdString(), timing.CpuMs });
                }

                // See Handle_PerfSnapshot: use the last fully-completed frame
                // so frameTimeMs/cpuMs/gpuWaitMs all describe the same frame.
                const RendererProfiler::FrameData& f = RendererProfiler::GetInstance().GetLastCompletedFrameData();
                PassTimings::FrameTotals totals;
                totals.FrameTimeMs = f.m_FrameTime;
                totals.CpuMs = f.m_CPUTime;
                // The whole-frame GPU time comes from the SAME snapshot as the
                // passes, not from the profiler's copy of it: the profiler's is
                // written at BeginFrame and could be one frame apart from this
                // read (#1337 criterion 4 — the frame IDs have to agree).
                totals.Gpu = gpuFrame.Frame;
                totals.GpuWaitMs = f.m_GPUWaitTime;
                totals.FenceWaitMs = f.m_FenceWaitTime;
                totals.PresentWaitMs = f.m_PresentWaitTime;
                // Parallel command recorder telemetry (#806): the profiler pulled
                // it at that frame's EndFrame(), so it describes the same frame
                // as the totals above.
                const RendererAPI::ParallelRecordingFrameStats& pr = f.m_ParallelRecording;
                totals.ParallelRecording.Regions = pr.Regions;
                totals.ParallelRecording.InlineRegions = pr.InlineRegions;
                totals.ParallelRecording.SecondariesExecuted = pr.SecondariesExecuted;
                totals.ParallelRecording.MergeConflicts = pr.MergeConflicts;
                totals.ParallelRecording.DeclinedGroups = pr.DeclinedGroups;
                totals.ParallelRecording.WorkerRecordMs = pr.WorkerRecordMs;
                totals.ParallelRecording.RegionWallMs = pr.RegionWallMs;
                totals.ParallelRecording.JoinWaitMs = pr.JoinWaitMs;
                for (const auto& region : pr.RegionTimings)
                {
                    std::vector<std::string> itemPassNames;
                    itemPassNames.reserve(static_cast<sizet>(region.ItemPassNames.Num()));
                    for (const auto& name : region.ItemPassNames)
                        itemPassNames.push_back(name.ToStdString());
                    totals.ParallelRecording.RegionTimings.push_back({ region.PassName.ToStdString(), region.Parallel,
                        region.WorkerRecordMs, region.RegionWallMs, region.JoinWaitMs,
                        std::vector<f64>(region.ItemRecordMs.begin(), region.ItemRecordMs.end()), std::move(itemPassNames),
                        region.SelectionSeedMs, region.AttachmentPrepareMs, region.SampledImagePrepareMs, region.PipelineLookupMs,
                        region.FrontendPrepareMs, ToString(region.Decision), region.Family.ToStdString(), region.WorkUnits,
                        region.MinWorkUnitsToFork, region.ItemCount });
                }
                // Async compute queue telemetry (#808), pulled from the same
                // completed-frame record so it describes the same frame.
                const RendererAPI::AsyncComputeFrameStats& ac = f.m_AsyncCompute;
                totals.AsyncCompute.BatchesOnComputeQueue = ac.BatchesOnComputeQueue;
                totals.AsyncCompute.BatchesDeclined = ac.BatchesDeclined;
                totals.AsyncCompute.OwnershipTransfers = ac.OwnershipTransfers;
                totals.AsyncCompute.ComputeSubmits = ac.ComputeSubmits;
                totals.AsyncCompute.DeclineReason = std::string(ac.DeclineReason);
                totals.AsyncCompute.QueueTimestampsShareOneDomain = ac.QueueTimestampsShareOneDomain;
                totals.GpuResultsAgeFrames = gpuFrame.AgeFrames;
                totals.GpuMeasurementFrameId = gpuFrame.FrameNumber;
                totals.CurrentFrameId = gpuFrame.CurrentFrameNumber;
                totals.GpuDroppedSlots = gpuFrame.DroppedSlots;
                totals.GpuUnstampedFrames = gpuFrame.UnstampedFrames;
                return PassTimings::BuildPassTimings(gpuPasses, cpuPasses, totals); });
            return ToolResult::Structured(j);
        }

        // ---- olo_perf_cpu_scopes (main-marshaled) -------------------------------
        // Per-scope CPU timings collected by PerformanceProfiler (every system in
        // Scene.cpp is wrapped in OLO_PERF_SCOPE / OLO_PERF_SCOPE_AUTO) — the same
        // data the editor's PerformanceLayer CPU Scopes table reads, exposed
        // read-only over MCP (#519). OLO_PERF_SCOPE compiles to a
        // no-op in Distribution builds, so this reports an explicit "unavailable"
        // status there rather than a misleadingly empty scope list — shaping (incl.
        // that degradation) lives in the pure McpCpuScopes.h so it unit-tests
        // without this TU.
        ToolResult Handle_PerfCpuScopes(IAutomationHost& host, const Json& args)
        {
            u32 limit = 0; // 0 = no limit
            if (args.contains("limit") && args["limit"].is_number_integer())
                limit = static_cast<u32>(std::clamp<long long>(args["limit"].get<long long>(), 1, 1000));

#if defined(OLO_DEBUG) || defined(OLO_RELEASE)
            constexpr bool scopesCompiledIn = true;
#else
            constexpr bool scopesCompiledIn = false;
#endif

            Json j = host.MarshalRead([limit]() -> Json
                                      {
                std::vector<CpuScopes::ScopeEntry> entries;
                if (Application* app = Application::TryGet())
                {
                    const auto& data = app->GetProfilerPreviousFrameData();
                    entries.reserve(data.size());
                    for (const auto& [name, perFrame] : data)
                        entries.push_back(CpuScopes::ScopeEntry{ name, perFrame.Time, perFrame.Samples });
                }
                return CpuScopes::BuildCpuScopes(entries, scopesCompiledIn, limit); });
            return ToolResult::Structured(j);
        }

        // olo_perf_pipeline_readiness (#1345). The snapshot is taken on the main
        // thread — the precache's readiness is re-evaluated against the builder
        // there — and shaped off it.
        ToolResult Handle_PerfPipelineReadiness(IAutomationHost& host, const Json& args)
        {
            const bool reset = args.value("reset", false);
            auto snapshot = std::make_shared<PipelineReadinessSnapshot>();
            (void)host.MarshalRead([snapshot, reset]() -> Json
                                   {
                *snapshot = RenderCommand::GetPipelineReadiness();
                // The skip gate lives above the RHI (#1651): its counters and
                // the policy in force come from the renderer, on every backend.
                snapshot->Skips = Renderer3D::GetPipelineSkipStats();
                if (reset)
                {
                    RenderCommand::ResetPipelineReadinessCounters();
                    Renderer3D::ResetPipelineSkipStats();
                }
                return Json::object(); });
            Json out = PipelineReadinessReport::ToJson(*snapshot);
            out["reset"] = reset;
            return ToolResult::Structured(out);
        }

    } // namespace

    void RegisterPerfTools(AutomationRegistry& registry)
    {
        RegisterCpuScopeRingTools(registry);
        RegisterStreamingResidencyTools(registry);
        {
            ToolDef tool;
            tool.Name = "olo_memory_report";
            tool.Toolset = "perf";
            tool.Title = "Renderer memory report";
            // The owner and capacity rows are the editor's own memory tables; a human
            // reads them as rows, not as JSON.
            tool.DualAudienceContent = true;
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "Physical-allocation-aware renderer memory report (issue #1342). GPU and CPU are separate objects, "
                "each with liveBytes (owner holds it), retiringBytes (released, backing not yet freed: in-flight "
                "retirement after a resize, reload or rebuild), residentBytes, committedBytes vs estimatedBytes (an "
                "allocator-reported size vs a format estimate), peakBytes and windowPeakBytes. Views and aliases add "
                "logical bytes only ('aliases'), never physical bytes. 'owners' attributes physical bytes to the owner "
                "scope that allocated them; 'capacity' is each owner's capacity versus last-frame active demand "
                "(transient pool, temporal histories, G-buffer, skin hand-off, shadows, reservoirs, frame arena, GPU "
                "Scene, ray tracing, groom) with alias savings. 'backend.reconciliation' compares tracked committed "
                "bytes with the allocator's own total (Vulkan/VMA: reconciled / untracked / overCounted; OpenGL: "
                "notObservable). 'backend.residency.status' is osReported, allocatorHeuristic or unknown. Any byte "
                "value that cannot be measured is null with an unknownReason, never 0. 'admission' (issue #1343) is "
                "memory admission against the device budget: per view the 'requested' quality beside the 'realized' "
                "one, 'reduced', the 'reason' (admitted, budgetUnknown, deviceBudget, transitionOverlap, "
                "recoveryHold, overBudgetAtFloor), 'level' of 'floorLevel', the 'activeRungs' of the reduction "
                "ladder, the budget with its source, and the transition counters; null when no renderer is "
                "admitting. Inject a budget with olo_memory_budget_set. Pass 'owner' (an owners[] "
                "name, e.g. \"Unattributed\") to get that owner's largest allocations in 'ownerDetail'.";
            tool.InputSchema = Schema::Object()
                                   .Prop("owner", Schema::String().Desc("Owner row to drill into; its largest live allocations are listed in ownerDetail."))
                                   .Prop("limit", Schema::Int().Min(1).Max(200).Desc("How many allocations ownerDetail lists (default 20)."))
                                   .NoAdditional();
            auto totals = Schema::Object()
                              .Prop("liveBytes", Schema::Int().Min(0))
                              .Prop("retiringBytes", Schema::Int().Min(0))
                              .Prop("residentBytes", Schema::Int().Min(0))
                              .Prop("committedBytes", Schema::Int().Min(0))
                              .Prop("estimatedBytes", Schema::Int().Min(0))
                              .Prop("liveCount", Schema::Int().Min(0))
                              .Prop("retiringCount", Schema::Int().Min(0))
                              .Prop("peakBytes", Schema::Int().Min(0))
                              .Prop("windowPeakBytes", Schema::Int().Min(0));
            tool.OutputSchema =
                Schema::Object()
                    .Prop("units", Schema::String().Desc("Always \"bytes\"."))
                    .Prop("gpu", Schema::Node(totals).Desc("Physical GPU backing, aliases excluded."))
                    .Prop("cpu", Schema::Node(totals).Desc("CPU-side bookings, never added to gpu."))
                    .Prop("aliases", Schema::Object()
                                         .Prop("count", Schema::Int().Min(0))
                                         .Prop("logicalBytes", Schema::Int().Min(0))
                                         .Prop("orphanCount", Schema::Int().Min(0).Desc("Views whose backing is untracked: a hole, not a saving.")))
                    .Prop("backend", Schema::Object()
                                         .Prop("name", Schema::String())
                                         .Prop("reconciliation", Schema::Object()
                                                                     .Prop("status", Schema::String())
                                                                     .Prop("observedAllocationBytes", Schema::NullableNumber())
                                                                     .Prop("trackedCommittedBytes", Schema::NullableNumber())
                                                                     .Prop("differenceBytes", Schema::NullableNumber()))
                                         .Prop("allocatorBlockBytes", Schema::NullableNumber())
                                         .Prop("residency", Schema::Object()
                                                                .Prop("status", Schema::String())
                                                                .Prop("heaps", Schema::Array(Schema::Object()))))
                    .Prop("admission", Schema::NullableObject().Desc("Requested vs realized quality under the memory budget (#1343): reduced, reason, level, "
                                                                     "floorLevel, activeRungs, budget, predicted, recovery, counters, views[]. Null when no "
                                                                     "renderer is admitting."))
                    .Prop("owners", Schema::Array(Schema::Object()
                                                      .Prop("owner", Schema::String())
                                                      .Prop("lifetime", Schema::String())
                                                      .Prop("gpuLiveBytes", Schema::Int().Min(0))
                                                      .Prop("gpuRetiringBytes", Schema::Int().Min(0))
                                                      .Prop("gpuPeakBytes", Schema::Int().Min(0))
                                                      .Prop("gpuSuballocatedBytes", Schema::Int().Min(0))
                                                      .Prop("cpuLiveBytes", Schema::Int().Min(0))
                                                      .Prop("cpuRetiringBytes", Schema::Int().Min(0))
                                                      .Prop("committedBytes", Schema::Int().Min(0))
                                                      .Prop("estimatedBytes", Schema::Int().Min(0))
                                                      .Prop("count", Schema::Int().Min(0))))
                    .Prop("capacity", Schema::Array(Schema::Object()
                                                        .Prop("owner", Schema::String())
                                                        .Prop("category", Schema::String())
                                                        .Prop("lifetime", Schema::String())
                                                        .Prop("source", Schema::String())
                                                        .Prop("domain", Schema::String())
                                                        .Prop("capacityBytes", Schema::NullableNumber())
                                                        .Prop("activeDemandBytes", Schema::NullableNumber())
                                                        .Prop("aliasSavingsBytes", Schema::NullableNumber())
                                                        .Prop("unknownReason", Schema::Raw(Json{ { "type", Json::array({ "string", "null" }) } }))))
                    .Prop("byType", Schema::Array(Schema::Object()
                                                      .Prop("type", Schema::String())
                                                      .Prop("bytes", Schema::Int().Min(0))
                                                      .Prop("count", Schema::Int().Min(0)))
                                        .Desc("Live physical bytes per resource type (CPU and GPU bookings); only non-empty types."))
                    .Prop("longLivedAllocations", Schema::Object()
                                                      .Prop("thresholdSeconds", Schema::Number())
                                                      .Prop("count", Schema::Int().Min(0))
                                                      .Desc("Backing allocations older than the threshold. Age only: persistent "
                                                            "resources belong here; it is not a leak count."))
                    .Prop("ownerDetail", Schema::Object()
                                             .Prop("owner", Schema::String())
                                             .Prop("known", Schema::Bool().Desc("False when no owner by that name ever booked an allocation."))
                                             .Prop("error", Schema::String())
                                             .Prop("largest", Schema::Array(Schema::Object()))
                                             .Desc("Only when 'owner' was passed: that owner's largest live allocations."))
                    .Required({ "units", "gpu", "cpu", "aliases", "backend", "owners", "capacity", "byType", "longLivedAllocations" });
            tool.MainMarshaled = false;
            tool.Handler = Handle_MemoryReport;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_memory_budget_set";
            tool.Toolset = "perf";
            tool.Title = "Inject a renderer memory budget";
            // Runtime state only: the override lives in the renderer for this
            // session, is never serialized, and `clear: true` takes it back. So it
            // is not a consented write (the class of olo_editor_pause and the
            // viewport / render overrides), and there is nothing for the undo
            // stack to hold. Idempotent: the same budget twice is the same state.
            tool.ProjectWrite = false;
            tool.Annotations = MutatingAnnotations(/*idempotent*/ true);
            tool.Undo = Automation::AutomationUndo::None;
            tool.Description =
                "Inject a device memory budget into the renderer's memory admission (issue #1343), to drive a "
                "quality reduction and its recovery on a live editor. 'megabytes' (MiB, > 0, at most 1048576) "
                "replaces whatever budget the device reports; 'clear: true' removes the injected budget (OLO_RENDERER_MEMORY_BUDGET_MB applies again when set, otherwise the device's own). "
                "Pass exactly one of the two. Under a budget the requested configuration does not fit, the governor "
                "reduces quality along one fixed ladder (pooled transient slack, SSGI history resolution, MSAA "
                "samples, optional groom / vegetation detail, then each optional technique's fallback) and climbs "
                "back only after a stable run of frames with headroom. The requested settings are never edited: "
                "read requested vs realized quality, the reason and the active rungs from 'admission' here or in "
                "olo_memory_report. The decision is taken at the NEXT frame, so the 'admission' in this reply is "
                "the one that was in force before the new budget was judged; call olo_memory_report a few frames "
                "later for the result. Session-global and ephemeral: nothing is saved, it is not an undo-stack "
                "entry, and it needs no write consent.";
            tool.InputSchema = MemoryBudget::InputSchema();
            tool.OutputSchema = MemoryBudget::OutputSchema();
            tool.MainMarshaled = true;
            tool.Handler = Handle_MemoryBudgetSet;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_snapshot";
            tool.Toolset = "perf";
            tool.Title = "Performance snapshot";
            // ~18 frame counters: a human scans them as an aligned table, the
            // model wants the object.
            tool.DualAudienceContent = true;
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "Live-profiler snapshot of the last completed frame: fps, frame/CPU/GPU time (ms), draw calls, "
                "instanced draws, triangles, state/shader/texture binds, and actual scene render resolution. "
                "Compare renderWidth/renderHeight with any olo_viewport_set_size override before trusting timings. "
                "Use draw calls and instancing counts to investigate low fps.\n\n"
                "Check liveness.ticking, frameIndex, msSinceLastFrame, iconified and focused before trusting frame "
                "tools: a minimized editor parks update/render, leaving old counters, stale screenshots and "
                "undrained input injection. Renderer-frame identity is separate from update-loop liveness.";
            tool.InputSchema = Schema::Object()
                                   .Prop("crowd", Schema::Bool().Desc("Also read back the crowd's culled member counts per LOD tier (crowdVisible). A synchronous GPU readback; default false."))
                                   .NoAdditional();
            tool.OutputSchema = Schema::Object()
                                    .Prop("fps", Schema::Number())
                                    .Prop("frameTimeMs", Schema::Number())
                                    .Prop("renderFrameNumber", Schema::Int().Min(0).Desc("Finalized renderer-frame identity; advances only when rendering runs, unlike liveness.frameIndex. Reset by profiler reset."))
                                    .Prop("renderFrameGeneration", Schema::Int().Min(0).Desc("Changes whenever renderer history is cleared; compare alongside renderFrameNumber across a sampling window."))
                                    .Prop("cpuMs", Schema::Number())
                                    .Prop("gpuMs", Schema::NullableNumber().Desc("Null when unmeasured; see gpuStatus. Never 0 for an unmeasured frame."))
                                    .Prop("gpuStatus", Schema::String().Desc("valid|pending|dropped|notStamped|outOfOrder|notTimed|unavailable."))
                                    .Prop("drawCalls", Schema::Int().Min(0))
                                    .Prop("instancedDrawCalls", Schema::Int().Min(0))
                                    .Prop("instancesRendered", Schema::Int().Min(0))
                                    .Prop("instancesBatched", Schema::Int().Min(0))
                                    .Prop("triangles", Schema::Int().Min(0))
                                    .Prop("vertices", Schema::Int().Min(0))
                                    .Prop("stateChanges", Schema::Int().Min(0))
                                    .Prop("shaderBinds", Schema::Int().Min(0))
                                    .Prop("textureBinds", Schema::Int().Min(0))
                                    .Prop("commandPackets", Schema::Int().Min(0))
                                    .Prop("sortingMs", Schema::Number())
                                    .Prop("cullingMs", Schema::Number())
                                    .Prop("crowdMembersSubmitted", Schema::Int().Min(0).Desc("Crowd members the crowd renderer was handed this frame, every view."))
                                    .Prop("animatedSubmissionMs", Schema::Number().Desc("CPU time submitting crowds and other skinned meshes this frame: the CPU half of their cost, apart from gpuMs."))
                                    .Prop("crowdVisible", Schema::Object()
                                                              .Prop("members", Schema::Int().Min(0))
                                                              .Prop("near", Schema::Int().Min(0))
                                                              .Prop("mid", Schema::Int().Min(0))
                                                              .Prop("far", Schema::Int().Min(0))
                                                              .Desc("Only with crowd=true: the active scene's crowd members and how many the GPU culling kept per LOD tier. Reading it waits for the GPU to finish the culling, so never ask for it inside a timing loop. Parts drawn one member at a time (a blending, transmissive or custom-shader material) are not culled there and not counted."))
                                    .Prop("gpuWaitMs", Schema::Number().Desc("fenceWaitMs + presentWaitMs."))
                                    .Prop("fenceWaitMs", Schema::Number().Desc("Blocked on the frame fence: the GPU is behind."))
                                    .Prop("presentWaitMs", Schema::Number().Desc("CPU time inside SwapBuffers. OpenGL: the present/vsync wait. Vulkan: the backend renders the frame inside SwapBuffers (#691), so this contains the frame's render work and is NOT a pacing signal; read fenceWaitMs instead."))
                                    .Prop("renderWidth", Schema::Int().Min(0).Desc("Actual SceneColor render-target width. Compare against a viewport override to spot a stale render size. Omitted when no graph is live."))
                                    .Prop("renderHeight", Schema::Int().Min(0).Desc("Actual SceneColor render-target height in pixels."))
                                    .Prop("displayWidth", Schema::Int().Min(0).Desc("Presented framebuffer width; differs from renderWidth when renderScale < 1."))
                                    .Prop("displayHeight", Schema::Int().Min(0))
                                    .Prop("renderScale", Schema::Number().Desc("Render scale in force, [0.25, 1.0]."))
                                    .Prop("liveness", EditorLiveness::SchemaNode())
                                    .Required({ "fps", "frameTimeMs", "cpuMs", "gpuMs", "drawCalls", "triangles" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfSnapshot;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_bottlenecks";
            tool.Toolset = "perf";
            tool.Title = "Bottleneck analysis";
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "The engine's automatic bottleneck analysis: which of CPU/GPU/Memory/IO is limiting the "
                "frame, a confidence score, a human description, and concrete recommendations.";
            tool.InputSchema = Schema::EmptyObject();
            tool.OutputSchema = Schema::Object()
                                    .Prop("bottleneck", Schema::String().Enum({ "CPU", "GPU", "Memory", "IO", "Balanced", "Unknown" }))
                                    .Prop("confidence", Schema::Number().Desc("Diagnosis confidence, 0-1."))
                                    .Prop("detail", Schema::String())
                                    .Prop("recommendations", Schema::Array(Schema::String()))
                                    .Required({ "bottleneck", "confidence", "detail", "recommendations" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfBottlenecks;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_frame_history";
            tool.Toolset = "perf";
            tool.Title = "Frame-time history";
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "A downsampled time series of recent frames (frameTimeMs, fps, drawCalls) from the profiler's "
                "ring buffer, for spotting spikes/trends. The server downsamples to 'points' samples. 'stats' "
                "holds the frame-time mean and p50/p95/p99/max over EVERY frame in the ring (up to 1024), not the "
                "downsampled series. 'worst' (optional) lists that many of the slowest frames, oldest first, with "
                "their ring position and their CPU / GPU / fence-wait / present-wait split -- what a hitch is and "
                "how often it comes. 'raw' returns EVERY frame in the ring instead of the downsampled series, each "
                "with that split: the data a percentile claim rests on.";
            tool.InputSchema = Schema::Object()
                                   .Prop("points", Schema::Int().Min(1).Max(300).Desc("Number of downsampled points to return (default 60)."))
                                   .Prop("worst", Schema::Int().Min(0).Max(64).Desc("How many of the slowest frames to list whole (default 0)."))
                                   .Prop("raw", Schema::Bool().Desc("Every frame in the ring, unsampled, oldest first, each with cpuMs / gpuMs / fenceWaitMs / presentWaitMs (ignores 'points'; default false)."))
                                   .NoAdditional();
            tool.OutputSchema = Schema::Object()
                                    .Prop("totalFrames", Schema::Int().Min(0).Desc("Frames in the profiler ring buffer, before downsampling."))
                                    .Prop("renderFrameGeneration", Schema::Int().Min(0).Desc("History generation; must match the sampling window snapshot."))
                                    .Prop("returned", Schema::Int().Min(0).Desc("Samples actually emitted after downsampling."))
                                    .Prop("series", Schema::Array(Schema::Object()
                                                                      .Prop("frameTimeMs", Schema::Number())
                                                                      .Prop("fps", Schema::Number())
                                                                      .Prop("drawCalls", Schema::Int().Min(0))
                                                                      .Prop("cpuMs", Schema::Number())
                                                                      .Prop("gpuMs", Schema::Number())
                                                                      .Prop("fenceWaitMs", Schema::Number())
                                                                      .Prop("presentWaitMs", Schema::Number()))
                                                        .Desc("Downsampled samples, oldest first (every frame, with its split, under 'raw'); empty when no frame history exists yet."))
                                    .Prop("stats", Schema::Object()
                                                       .Prop("frames", Schema::Int().Min(0).Desc("Frames with a recorded time."))
                                                       .Prop("meanMs", Schema::Number())
                                                       .Prop("p50Ms", Schema::Number())
                                                       .Prop("p95Ms", Schema::Number())
                                                       .Prop("p99Ms", Schema::Number())
                                                       .Prop("maxMs", Schema::Number())
                                                       .Desc("Frame-time statistics over every frame in the ring (nearest-rank percentiles)."))
                                    .Prop("worst", Schema::Array(Schema::Object()
                                                                     .Prop("ringIndex", Schema::Int().Min(0))
                                                                     .Prop("frameTimeMs", Schema::Number())
                                                                     .Prop("cpuMs", Schema::Number())
                                                                     .Prop("gpuMs", Schema::Number())
                                                                     .Prop("fenceWaitMs", Schema::Number())
                                                                     .Prop("presentWaitMs", Schema::Number())
                                                                     .Prop("gpuWaitMs", Schema::Number())
                                                                     .Prop("drawCalls", Schema::Int().Min(0)))
                                                       .Desc("The slowest frames, oldest first; present only when 'worst' was asked for."))
                                    .Required({ "totalFrames", "returned", "series", "stats" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfFrameHistory;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_capture_frame";
            tool.Toolset = "perf";
            tool.Title = "Capture frame profile";
            // Triggers a one-frame diagnostic capture but observes-only — no
            // camera/setting/file/scene change the caller can see (see builder note).
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "Capture the current frame and return its breakdown: frame totals, render passes, and the "
                "top-K draw calls by GPU time. Per-pass detail requires the editor's frame-capture "
                "instrumentation; frame-level totals are always returned.";
            tool.InputSchema = Schema::Object()
                                   .Prop("topK", Schema::Int().Min(1).Max(50).Desc("How many of the most expensive draw calls to return (default 10)."))
                                   .NoAdditional();
            tool.OutputSchema = Schema::Object()
                                    .Prop("frameNumber", Schema::Int().Min(0))
                                    .Prop("stats", Schema::Object()
                                                       .Prop("drawCalls", Schema::Int().Min(0))
                                                       .Prop("totalCommands", Schema::Int().Min(0))
                                                       .Prop("batchedCommands", Schema::Int().Min(0))
                                                       .Prop("stateChanges", Schema::Int().Min(0))
                                                       .Prop("shaderBinds", Schema::Int().Min(0))
                                                       .Prop("textureBinds", Schema::Int().Min(0))
                                                       .Prop("sortMs", Schema::Number())
                                                       .Prop("batchMs", Schema::Number())
                                                       .Prop("executeMs", Schema::Number())
                                                       .Prop("totalMs", Schema::Number()))
                                    .Prop("topDrawCalls", Schema::Array(Schema::Object()
                                                                            .Prop("name", Schema::String())
                                                                            .Prop("type", Schema::String())
                                                                            .Prop("gpuMs", Schema::Number()))
                                                              .Desc("At most topK post-batch draw commands, sorted by GPU time descending."))
                                    .Prop("note", Schema::String().Desc("Fixed provenance note pointing at olo_render_frame_breakdown for the per-command breakdown."))
                                    .Required({ "frameNumber", "stats", "topDrawCalls", "note" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfCaptureFrame;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_pass_timings";
            tool.Toolset = "perf";
            tool.Title = "Per-pass GPU timings";
            // A per-pass gpuMs/cpuMs table is THE "where did the frame go" read.
            tool.DualAudienceContent = true;
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "Whole-frame GPU time split by render-graph pass (Shadow vs Scene vs GTAO vs Bloom vs "
                "ToneMap...). Each pass carries its GPU time (always-on timestamp queries, resolved a few "
                "frames after issue) and its CPU dispatch time from the live graph. ScenePass "
                "additionally reports subPasses splitting its GPU time into DepthPrepass vs Color (no "
                "DepthPrepass sub-entry = depth prepass off; sub-pass times are inside the parent's gpuMs, "
                "not additional). EVERY gpuMs is null-or-a-number with a gpuStatus beside it (issue #1337): "
                "null means no measurement exists and gpuStatus says which of pending/dropped/notStamped/"
                "outOfOrder/notTimed/unavailable applied — it never means the pass was free. passGpuTotalMs "
                "sums only the measured top-level passes, so check passGpuTotalIsComplete (and "
                "unmeasuredPasses) before treating it as the frame's pass time; unattributedGpuMs is frame "
                "GPU time spent between/outside the timed passes and is null unless the frame span and every "
                "pass were measured. gpuMeasurementFrameId vs currentFrameId say which frame each half "
                "describes. Frame totals split the GPU-bound signal three ways: gpuWaitMs (the sum), "
                "fenceWaitMs (blocked on the frame fence — the GPU is behind) and presentWaitMs (the "
                "SwapBuffers span: a present/vsync wait on OpenGL, but on Vulkan the frame is recorded and "
                "submitted inside SwapBuffers, so there it contains the render work and is not a pacing "
                "signal — use recordingBreakdown.elapsedRecordingWallMs). Check gpuResultsStale before trusting the "
                "numbers on very long/GPU-backlogged frames: true means the GPU fell behind far enough that a "
                "timestamp slot was dropped rather than resolved, so the numbers describe an old, possibly "
                "unrepresentative frame; gpuDroppedSlots counts how many frames were lost that way. "
                "parallelRecording is the parallel command recorder's telemetry "
                "for the same frame (issue #806): regions (RecordParallel calls that forked) vs inlineRegions, "
                "secondariesExecuted; all zero on OpenGL, whose facade default reports nothing. Vulkan reports item and region timings for both inline and parallel execution. "
                "The frame's recording times are in recordingBreakdown, each labelled ELAPSED or SUM: "
                "summedWorkerCpuMs (summed per-item record time) vs elapsedRecordingWallMs (fork-to-join wall "
                "time). "
                "mergeConflicts > 0 means two items transitioned the same subresource "
                "differently - a bug in the pass that forked, never a driver condition.";
            tool.InputSchema = Schema::EmptyObject();
            tool.OutputSchema = Schema::Object()
                                    .Prop("frame", Schema::Object()
                                                       .Prop("frameTimeMs", Schema::Number())
                                                       .Prop("cpuMs", Schema::Number())
                                                       .Prop("gpuMs", Schema::NullableNumber().Desc("Whole-frame GPU time, or null when no measurement exists — see gpuStatus. Never 0 for an unmeasured frame (#1337)."))
                                                       .Prop("gpuStatus", Schema::String().Desc("valid | pending | dropped | notStamped | outOfOrder | notTimed | unavailable."))
                                                       .Prop("gpuWaitMs", Schema::Number().Desc("fenceWaitMs + presentWaitMs — the combined GPU-bound signal."))
                                                       .Prop("fenceWaitMs", Schema::Number().Desc("CPU blocked on the frame fence: the GPU is behind."))
                                                       .Prop("presentWaitMs", Schema::Number().Desc("CPU time inside SwapBuffers. A present/vsync wait on OpenGL; on Vulkan it contains the frame's recording and submit (#691), so it is not a pacing signal."))
                                                       .Prop("gpuMeasurementFrameId", Schema::Int().Min(0).Desc("Frame the GPU numbers describe."))
                                                       .Prop("currentFrameId", Schema::Int().Min(0).Desc("Frame the CPU numbers describe; normally 1-3 ahead of gpuMeasurementFrameId.")))
                                    .Prop("parallelRecording", Schema::Object()
                                                                   .Prop("regions", Schema::Int().Min(0).Desc("RecordParallel calls that forked onto task workers this frame."))
                                                                   .Prop("inlineRegions", Schema::Int().Min(0).Desc("RecordParallel calls that ran inline on the render thread (backend unsupported, declined, or fewer than 2 items)."))
                                                                   .Prop("secondariesExecuted", Schema::Int().Min(0).Desc("Secondary command buffers executed into the primary at the join."))
                                                                   .Prop("mergeConflicts", Schema::Int().Min(0).Desc("Subresources two items transitioned differently (ADR 0011 amendment (92) rule 5). Any non-zero value is a bug in the pass that forked."))
                                                                   .Prop("regionTimings", Schema::Array(Schema::Object()
                                                                                                            .Prop("pass", Schema::String())
                                                                                                            .Prop("parallel", Schema::Bool())
                                                                                                            .Prop("workerRecordMs", Schema::Number())
                                                                                                            .Prop("regionWallMs", Schema::Number())
                                                                                                            .Prop("joinWaitMs", Schema::Number())
                                                                                                            .Prop("itemRecordMs", Schema::Array(Schema::Number()))
                                                                                                            .Prop("itemPassNames", Schema::Array(Schema::String()))
                                                                                                            .Prop("selectionSeedMs", Schema::Number())
                                                                                                            .Prop("attachmentPrepareMs", Schema::Number())
                                                                                                            .Prop("sampledImagePrepareMs", Schema::Number())
                                                                                                            .Prop("pipelineLookupMs", Schema::Number())))
                                                                   .Desc("Parallel recorder telemetry for the same frame as `frame`; Vulkan reports both inline and parallel regions in execution order. OpenGL reports zeros."))
                                    .Prop("passes", Schema::Array(Schema::Object()
                                                                      .Prop("pass", Schema::String())
                                                                      .Prop("gpuMs", Schema::NullableNumber().Desc("This pass's GPU time, or null when it was not measured — see gpuStatus."))
                                                                      .Prop("gpuStatus", Schema::String().Desc("valid | pending | dropped | notStamped | outOfOrder | notTimed | unavailable."))
                                                                      .Prop("cpuMs", Schema::Number())
                                                                      .Prop("subPasses", Schema::Array(Schema::Object()
                                                                                                           .Prop("name", Schema::String())
                                                                                                           .Prop("gpuMs", Schema::NullableNumber())
                                                                                                           .Prop("gpuStatus", Schema::String()))
                                                                                             .Desc("GPU sub-pass brackets stamped inside this pass (e.g. ScenePass DepthPrepass/Color). Contained in the parent's gpuMs; absent when the pass has no sub-brackets."))))
                                    .Prop("recordingBreakdown", Schema::Object()
                                                                    .Prop("elapsedRecordingWallMs", Schema::Number().Desc("ELAPSED: summed fork-to-join wall time on the render thread."))
                                                                    .Prop("summedWorkerCpuMs", Schema::Number().Desc("A SUM of per-item recording time across workers (including caller items and inline regions), NOT elapsed time. Legitimately exceeds elapsedRecordingWallMs when work ran concurrently."))
                                                                    .Prop("joinWaitMs", Schema::Number().Desc("ELAPSED, inside the wall time: after the caller's last item until the parallel loop returned, including scheduler/join bookkeeping."))
                                                                    .Prop("summedCpuPrepareMs", Schema::Number().Desc("A SUM: caller-side setup per region. Zero unless OLO_VK_RECORDING_COSTS=1."))
                                                                    .Prop("note", Schema::String())
                                                                    .Desc("The frame's parallel-recording times, each labelled ELAPSED or SUM so they are not added together (#1337 criterion 2). The frame's fence / present waits and GPU execution time are frame.fenceWaitMs / presentWaitMs / gpuMs, all ELAPSED."))
                                    .Prop("passGpuTotalMs", Schema::Number().Desc("Sum of the MEASURED top-level passes. A lower bound unless passGpuTotalIsComplete."))
                                    .Prop("unmeasuredPasses", Schema::Int().Min(0).Desc("Passes that carried no GPU measurement, so are missing from passGpuTotalMs."))
                                    .Prop("passGpuTotalIsComplete", Schema::Bool().Desc("True when every pass contributed to passGpuTotalMs."))
                                    .Prop("unattributedGpuMs", Schema::NullableNumber().Desc("Frame GPU time outside the timed passes, or null when the frame span or any pass was unmeasured (the subtraction would attribute the missing passes' time to it)."))
                                    .Prop("gpuResultsAgeFrames", Schema::Int().Min(0).Desc("How many frames old the GPU numbers are (results resolve 1-3 frames after issue)."))
                                    .Prop("gpuDroppedSlots", Schema::Int().Min(0).Desc("Timestamp slots discarded since startup because the GPU fell more than a ring behind. Each is a frame never measured."))
                                    .Prop("gpuUnstampedFrames", Schema::Int().Min(0).Desc("Frames the backend declined to stamp at all. A different fault from gpuDroppedSlots: the instrument is not working, rather than the GPU being behind."))
                                    .Prop("gpuResultsStatus", Schema::String().Desc("The frame sample's status, repeated at top level as the one word to branch on."))
                                    .Prop("gpuResultsStale", Schema::Bool().Desc("True when gpuResultsAgeFrames is at or beyond the timer pool's slot count — a slot was dropped rather than resolved, so gpuMs/passes are from a stale frame."))
                                    .Required({ "frame", "passes", "passGpuTotalMs", "parallelRecording" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfPassTimings;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_cpu_scopes";
            tool.Toolset = "perf";
            tool.Title = "Per-scope CPU timings";
            // Literally the editor's PerformanceLayer CPU Scopes table — the
            // strongest possible evidence a human wants it back as a table.
            tool.DualAudienceContent = true;
            tool.Annotations = ReadOnlyAnnotations();
            tool.Description =
                "Per-scope CPU time from PerformanceProfiler — every system in Scene.cpp (and other "
                "OLO_PERF_SCOPE / OLO_PERF_SCOPE_AUTO call sites) reports how long it took last frame, sorted "
                "descending by time. Mirrors the editor's PerformanceLayer CPU Scopes table. OLO_PERF_SCOPE is "
                "compiled out entirely in Distribution builds; this reports status \"unavailable\" there instead "
                "of an empty list. status \"ok_no_data\" means the build supports scope timing but nothing was "
                "recorded last frame (e.g. queried before the first frame completed).";
            tool.InputSchema = Schema::Object()
                                   .Prop("limit", Schema::Int().Min(1).Max(1000).Desc("Max scopes to return, sorted by time descending (default: all)."))
                                   .NoAdditional();
            tool.OutputSchema = Schema::Object()
                                    .Prop("status", Schema::String().Enum({ "ok", "ok_no_data", "unavailable" }))
                                    .Prop("note", Schema::String())
                                    .Prop("scopes", Schema::Array(Schema::Object()
                                                                      .Prop("name", Schema::String())
                                                                      .Prop("timeMs", Schema::Number())
                                                                      .Prop("samples", Schema::Int().Min(0))))
                                    .Prop("totalTimeMs", Schema::Number())
                                    .Prop("scopeCount", Schema::Int().Min(0).Desc("Total distinct scopes recorded last frame, before `limit` truncation."))
                                    .Required({ "status", "note", "scopes", "totalTimeMs", "scopeCount" });
            tool.MainMarshaled = true;
            tool.Handler = Handle_PerfCpuScopes;
            registry.Register(std::move(tool));
        }

        {
            ToolDef tool;
            tool.Name = "olo_perf_pipeline_readiness";
            tool.Toolset = "perf";
            tool.Title = "Pipeline readiness and first-use hitches";
            // `reset` zeroes the counters after reading them, so a measurement
            // window can start clean; nothing in the project changes.
            tool.Annotations = MutatingAnnotations(/*idempotent*/ false);
            tool.Description =
                "PSO precaching and first-use hitch counters (#1345). On Vulkan: pipelines prepared ahead of their "
                "first draw (preparedFirstUses, the complete-PSO hits) against draws that had to create one "
                "synchronously, split into never requested, requested too late (still queued / in flight) and "
                "retried after a failure; the draw-thread time those cost (blockingCreateMs / blockingCreateMaxMs); "
                "failed creations; pipeline-cache hits from creation feedback; the request queue and per-frame "
                "budget; and readiness per selected rendering configuration (renderReady, shaders still pending, "
                "shaders the manifest does not know yet, and readyClaimViolations: draws that needed a pipeline for "
                "a shader already declared ready). declarations (#1669): how many draws the render passes declare, "
                "how many requests came from them, and undeclaredDraws / undeclared: draws recorded inside a "
                "render-graph pass whose pipeline no pass declared, each named by pass, shader and targets (the "
                "pass must add an RGBuilder::DeclareDraw to its Setup). skips (#1651, every backend): the policy for "
                "a mesh component whose pipeline is requested and still compiling (skip-component in a packaged "
                "runtime, create-synchronously in the editor, OLO_PSO_SKIP_WHILE_COMPILING overrides), mesh-frames "
                "skipped, distinct waits, how many meshes are waiting now and the longest waits by entity. "
                "On every backend: shader source compiles, SPIR-V cache hits, "
                "module creates, program links, program-binary hits and uses (a bind, a raw program fetch) that "
                "forced an unfinished GL link. "
                "OpenGL reports model opengl-program-link with pipelines null: it has no pipeline objects, and the "
                "driver's first-draw recompile is listed as unmeasurable. reset=true zeroes the counters after "
                "this read (start of a measurement window). Hitch frames also show the creation as the "
                "Vulkan::PipelineBlockingCreate scope in olo_perf_cpu_scope_ring.";
            tool.InputSchema = Schema::Object()
                                   .Prop("reset", Schema::Bool().Desc("Zero the counters after reading them (default false)."))
                                   .NoAdditional();
            tool.OutputSchema = Schema::Object()
                                    .Prop("status", Schema::String().Enum({ "ok" }))
                                    .Prop("model", Schema::String().Enum({ "none", "vulkan-pipeline-objects", "opengl-program-link" }))
                                    .Prop("note", Schema::String())
                                    .Prop("reset", Schema::Bool())
                                    .Prop("shaders", Schema::Object().Desc("Shader preparation counters, every backend."))
                                    .Prop("pipelines", Schema::NullableObject().Desc("Vulkan PSO counters; null on OpenGL."))
                                    .Prop("declarations", Schema::NullableObject().Desc("Pass draw declarations and undeclared draws (Vulkan); null on OpenGL."))
                                    .Prop("skips", Schema::Object().Desc("Skip-while-compiling gate: policy and counters, every backend."))
                                    .Prop("readiness", Schema::NullableObject().Desc("Vulkan readiness for the selected configuration; null on OpenGL."))
                                    .Prop("unmeasurable", Schema::Array(Schema::String()))
                                    .Required({ "status", "model", "shaders", "reset" });
            tool.MainMarshaled = false;
            tool.Handler = Handle_PerfPipelineReadiness;
            registry.Register(std::move(tool));
        }
    }
} // namespace OloEngine::MCP
