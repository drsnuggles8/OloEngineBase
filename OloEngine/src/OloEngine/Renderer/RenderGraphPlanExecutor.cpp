#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Renderer/RenderGraphPlanExecutor.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"

#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Debug/RenderTargetCopyLedger.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RHI/RHIGpuFence.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string_view>
#include <vector>

namespace OloEngine::RenderGraphPlanExecutor
{
    auto ExecutePlan(const ExecuteInput& input) -> TArray64<RenderGraph::ExecutionTiming>
    {
        OLO_PROFILE_FUNCTION();

        using SubmissionCommand = RenderGraph::SubmissionCommand;
        using ExecutionTiming = RenderGraph::ExecutionTiming;

        TArray64<ExecutionTiming> timings;
        if (LaunchProgressChannel::Active)
            LaunchTimeline::Mark("graph_begin");
        timings.Reserve(input.SubmissionPlan.size());

        // One fence/value per immutable plan edge. The plan is backend-neutral;
        // a concrete GpuFence exists only while a backend can actually submit
        // the producer segment separately from the consumer segment. Keeping
        // the normal MemoryBarrier commands in the plan is intentional: a
        // timeline wait supplies submission ordering, not resource visibility
        // or image-layout transition work (ADR 0011 §6).
        struct RuntimeFence
        {
            Ref<RHI::GpuFence> Fence;
            u64 Value = 0;
        };
        bool splitSubmissionEnabled = input.SupportsFenceSubmission
                                          ? input.SupportsFenceSubmission()
                                          : input.Context.SupportsFenceSubmission();
        // Fence indices are dense plan-local IDs. A vector avoids hashing and
        // node allocation on every frame; it stays empty for the overwhelmingly
        // common no-split plan. Reachability is cached because each edge is
        // visited once at its signal and again at its wait.
        std::vector<RuntimeFence> runtimeFences;
        std::vector<i8> fenceReachability;
        bool hasPendingFenceSignals = false;
        bool hasPendingFenceWaits = false;
        const auto fenceEdgeIsReachable = [&input, &fenceReachability](const RenderGraph::FenceEdge& edge)
        {
            if (fenceReachability.size() <= edge.Index)
                fenceReachability.resize(static_cast<sizet>(edge.Index) + 1u, static_cast<i8>(-1));
            i8& cached = fenceReachability[edge.Index];
            if (cached < 0)
            {
                cached = static_cast<i8>(input.IsPassReachable(edge.ProducerPass.ToView()) &&
                                         input.IsPassReachable(edge.ConsumerPass.ToView()));
            }
            return cached != 0;
        };

        // Submit all commands accumulated up to the next consumer boundary.
        // Keeping a signal staged until that boundary lets one submission
        // cover several producer passes, while ensuring an async-batch debug
        // label never spans two Vulkan command buffers. Wait-only work normally
        // stays attached to a later producer segment; the final call opts in to
        // flushing it so the per-execution fence objects outlive their submit.
        const auto submitPendingFenceOps = [&](const bool includeWaitOnly = false)
        {
            if (!splitSubmissionEnabled || (!hasPendingFenceSignals && !(includeWaitOnly && hasPendingFenceWaits)))
                return;

            const bool submitted = input.SubmitFenceSegment
                                       ? input.SubmitFenceSegment()
                                       : input.Context.SubmitFenceSegment();
            if (!submitted)
            {
                OLO_CORE_WARN("RenderGraph: backend declined the split-barrier producer submit; "
                              "falling back to full barriers for this frame");
                splitSubmissionEnabled = false;
            }
            hasPendingFenceSignals = false;
            hasPendingFenceWaits = false;
        };

        const auto executeRecordingGroup = [&](std::span<const SubmissionCommand> commands)
        {
            auto& api = input.RecordingAPI ? *input.RecordingAPI : RenderCommand::GetRendererAPI();
            // Mid-frame capture must observe the exact pass boundary. The
            // ordinary executor preserves that hook's full ownership contract.
            if (input.PostPassHook || !api.SupportsParallelRecording())
                return false;

            std::vector<const SubmissionCommand*> passes;
            for (const auto& command : commands)
            {
                if (command.CommandKind == SubmissionCommand::Kind::Pass)
                {
                    if (!command.NodePointer || !input.IsPassReachable(command.NodeName.ToView()))
                        return false;
                    passes.push_back(&command);
                }
            }
            if (passes.size() < 2)
                return false;

            // Declining AFTER this point costs the group twice: the fallback
            // re-runs every member through Execute(), which prepares it again.
            // The decline cannot be predicted without preparing (the physical
            // resource uses are what PrepareParallelRecording returns), so it
            // is counted and named instead of being absorbed silently — a
            // group that declines in steady state is a planner bug, and only a
            // number that moves will say so.
            const auto decline = [&api, &passes](const char* reason, std::string_view passName)
            {
                api.NoteDeclinedRecordingGroup();
                // Warn once — the per-frame count is the metric; the log line
                // only has to name the pass and the reason the first time.
                static bool warned = false;
                if (!warned)
                {
                    warned = true;
                    OLO_CORE_WARN("[RenderGraph] recording group of {} passes declined at '{}' ({}); its members are "
                                  "prepared twice per frame and recorded sequentially",
                                  passes.size(), passName, reason);
                }
                return false;
            };

            std::vector<RGPreparedPass> prepared;
            std::vector<RGCommandContext> contexts;
            prepared.reserve(passes.size());
            contexts.reserve(passes.size());
            u32 instanceCapacity = 1u;
            for (const auto* pass : passes)
            {
                // Resolve lazy graph state and snapshot mutable uploads on the
                // caller. Each worker receives an independent active-pass label.
                auto context = input.Context.CreateRecordingLane(pass->RecordingLane);
                context.BeginPass(pass->NodeName.ToView());
                // Preparation runs on the caller and may touch out-of-band
                // state; attribute it to this member (#1331).
                auto recording = [&]
                {
#if defined(OLO_DEBUG) || defined(OLO_RELEASE)
                    ScopedPerformanceTimer scope(pass->NodeName.GetData(), GetGlobalPerformanceProfiler(), false);
#endif
                    const RGOutOfBand::ScopedActivePass activePass(input.OutOfBandLedger, pass->NodeName.ToView());
                    const RenderTargetCopyLedger::ScopedPass copyPass(pass->NodeName.ToView());
                    const RendererMemoryOwnerScope memoryOwner(pass->NodeName.ToView(), MemoryLifetime::PassOwned);
                    return pass->NodePointer->PrepareParallelRecording(context);
                }();
                if (!recording.Record)
                    return decline("pass prepared no recording body", pass->NodeName.ToView());
                for (const auto& previous : prepared)
                    if (RecordingResourcesConflict(previous, recording))
                        return decline("physical resource use conflicts with an earlier member", pass->NodeName.ToView());
                instanceCapacity = std::max(instanceCapacity, recording.InstanceCapacity);
                prepared.push_back(std::move(recording));
                contexts.push_back(std::move(context));
            }

            // The planner proved these passes independent; the physical-use
            // check above additionally ruled out transient aliasing. Therefore
            // all incoming transitions can precede the fork. A consumer's
            // transition is outside this group and remains after the join.
            if (input.RuntimeBarrierExecutionEnabled)
            {
                for (const auto& command : commands)
                {
                    if (command.CommandKind != SubmissionCommand::Kind::MemoryBarrier)
                        continue;
                    TArray64<RHI::Barrier> resolved;
                    if (input.GraphForBarrierResolution && !command.Transitions.IsEmpty())
                        resolved = input.GraphForBarrierResolution->ResolveTransitionsToBarriers(std::span<const RenderGraph::ResourceTransition>(command.Transitions.GetData(), static_cast<sizet>(command.Transitions.Num())));
                    input.Context.IssueBarrierBatch(command.Barriers, std::span<const RHI::Barrier>(resolved.GetData(), static_cast<sizet>(resolved.Num())));
                }
            }

            std::vector<f64> recordMs(passes.size());
            std::vector<std::string> passNames;
            for (const auto* pass : passes)
                passNames.push_back(pass->NodeName.ToStdString());
            // Before the fork: each item starts from a copy of what the
            // render thread has bound.
            if (input.PassEntryPublication)
                input.PassEntryPublication();
            api.RecordParallelOrdered(static_cast<u32>(passes.size()), [&](u32 lane)
                                      {
#if defined(OLO_DEBUG) || defined(OLO_RELEASE)
                    ScopedPerformanceTimer scope(passes[lane]->NodeName.GetData(), GetGlobalPerformanceProfiler(), false);
#endif
                    const auto start = std::chrono::steady_clock::now();
                    api.PushDebugGroup(0u, passes[lane]->NodeName.ToView());
                    struct EndDebugGroup
                    {
                        RendererAPI& API;
                        ~EndDebugGroup() { API.PopDebugGroup(); }
                    } endDebugGroup{ api };
                    const RenderTargetCopyLedger::ScopedPass copyPass(passes[lane]->NodeName.ToView());
                    prepared[lane].Record(contexts[lane]);
                    recordMs[lane] = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
                    contexts[lane].EndPass(); }, [&](u32 lane)
                                      { GPUPassTimerPool::GetInstance().BeginPass(passes[lane]->NodeName.ToStdString()); }, [&](u32 lane)
                                      {
                    GPUPassTimerPool::GetInstance().EndPass();
                    if (prepared[lane].Publish)
                    {
                        const RGOutOfBand::ScopedActivePass activePass(input.OutOfBandLedger, passes[lane]->NodeName.ToView());
                        const RenderTargetCopyLedger::ScopedPass copyPass(passes[lane]->NodeName.ToView());
                        prepared[lane].Publish();
                    } }, instanceCapacity, passNames);
            for (u32 lane = 0; lane < passes.size(); ++lane)
                timings.Add({ .NodeName = passes[lane]->NodeName, .CpuMs = recordMs[lane] });
            return true;
        };

        // Each command kind maps to a distinct action; barrier placement and
        // async-compute batch boundaries are encoded in the plan so this
        // loop requires no topology lookups or per-frame map probes.
        for (sizet commandIndex = 0; commandIndex < input.SubmissionPlan.size(); ++commandIndex)
        {
            const auto& cmd = input.SubmissionPlan[commandIndex];
            if (cmd.RecordingGroup != UINT32_MAX &&
                (commandIndex == 0 || input.SubmissionPlan[commandIndex - 1].RecordingGroup != cmd.RecordingGroup))
            {
                sizet end = commandIndex + 1;
                while (end < input.SubmissionPlan.size() && input.SubmissionPlan[end].RecordingGroup == cmd.RecordingGroup)
                    ++end;
                if (executeRecordingGroup(input.SubmissionPlan.subspan(commandIndex, end - commandIndex)))
                {
                    commandIndex = end - 1;
                    continue;
                }
            }
            switch (cmd.CommandKind)
            {
                case SubmissionCommand::Kind::BatchBegin:
                {
                    // A batch opens a backend debug scope. Flush before doing
                    // that so the scope begins and ends in one command buffer.
                    submitPendingFenceOps();
                    input.Context.BeginAsyncBatch(cmd.BatchIndex);
                    if (input.BatchEventHook)
                        input.BatchEventHook(cmd.BatchIndex, true);
                    break;
                }
                case SubmissionCommand::Kind::BatchEnd:
                {
                    input.Context.EndAsyncBatch(cmd.BatchIndex);
                    if (input.BatchEventHook)
                        input.BatchEventHook(cmd.BatchIndex, false);
                    break;
                }
                case SubmissionCommand::Kind::FenceWait:
                {
                    if (!splitSubmissionEnabled)
                        break;

                    // The immutable plan also contains branches culled for
                    // this execution. They own no producer or consumer work
                    // and therefore need no runtime semaphore operation.
                    if (std::ranges::none_of(cmd.FenceEdges, fenceEdgeIsReachable))
                        break;

                    // The preceding producer must be a distinct submission
                    // before its timeline value can be waited on. BatchEnd
                    // (when present) has already closed its debug scope.
                    submitPendingFenceOps();
                    if (!splitSubmissionEnabled)
                        break;

                    // Producer commands precede their consumers in the
                    // topological plan, so every edge should already have a
                    // staged value. If a backend declines a prior segment the
                    // whole fence path is disabled, leaving the normal barrier
                    // path as the conservative fallback rather than queuing an
                    // unsatisfiable wait.
                    bool canStage = true;
                    for (const auto& edge : cmd.FenceEdges)
                    {
                        if (!fenceEdgeIsReachable(edge))
                            continue;
                        if (edge.Index >= runtimeFences.size() || !runtimeFences[edge.Index].Fence ||
                            runtimeFences[edge.Index].Value == 0u)
                        {
                            OLO_CORE_WARN("RenderGraph: split-barrier wait for '{}' -> '{}' had no producer value; "
                                          "falling back to full barriers for this frame",
                                          edge.ProducerPass.ToView(), edge.ConsumerPass.ToView());
                            canStage = false;
                            break;
                        }
                    }
                    if (!canStage)
                    {
                        splitSubmissionEnabled = false;
                        break;
                    }

                    bool stagedWait = false;
                    for (const auto& edge : cmd.FenceEdges)
                    {
                        if (!fenceEdgeIsReachable(edge))
                            continue;
                        auto& runtime = runtimeFences[edge.Index];
                        runtime.Fence->QueueWait(runtime.Value);
                        stagedWait = true;
                    }
                    hasPendingFenceWaits = hasPendingFenceWaits || stagedWait;
                    break;
                }
                case SubmissionCommand::Kind::FenceSignal:
                {
                    if (!splitSubmissionEnabled)
                        break;

                    // Do all construction before staging any signal: if a
                    // device cannot create one timeline semaphore, an earlier
                    // edge in this fan-out must not be left pending against a
                    // submission the executor then declines to make.
                    bool canStage = true;
                    bool stagedSignal = false;
                    for (const auto& edge : cmd.FenceEdges)
                    {
                        if (!fenceEdgeIsReachable(edge))
                            continue;

                        if (runtimeFences.size() <= edge.Index)
                            runtimeFences.resize(static_cast<sizet>(edge.Index) + 1u);
                        auto& runtime = runtimeFences[edge.Index];
                        if (!runtime.Fence)
                            runtime.Fence = input.CreateGpuFence ? input.CreateGpuFence() : RHI::GpuFence::Create();
                        if (!runtime.Fence)
                        {
                            OLO_CORE_WARN("RenderGraph: split-barrier signal for '{}' -> '{}' could not create a GPU fence; "
                                          "falling back to full barriers for this frame",
                                          edge.ProducerPass.ToView(), edge.ConsumerPass.ToView());
                            canStage = false;
                            break;
                        }
                    }
                    if (!canStage)
                    {
                        splitSubmissionEnabled = false;
                        break;
                    }

                    for (const auto& edge : cmd.FenceEdges)
                    {
                        if (!fenceEdgeIsReachable(edge))
                            continue;

                        auto& runtime = runtimeFences[edge.Index];
                        const u64 value = runtime.Fence->NextValue();
                        if (value == std::numeric_limits<u64>::max())
                        {
                            OLO_CORE_ERROR("RenderGraph: split-barrier fence for '{}' -> '{}' exhausted its timeline; "
                                           "falling back to full barriers for this frame",
                                           edge.ProducerPass.ToView(), edge.ConsumerPass.ToView());
                            splitSubmissionEnabled = false;
                            break;
                        }
                        runtime.Value = value;
                        runtime.Fence->QueueSignal(value);
                        stagedSignal = true;
                    }
                    hasPendingFenceSignals = hasPendingFenceSignals || (splitSubmissionEnabled && stagedSignal);
                    break;
                }
                case SubmissionCommand::Kind::MemoryBarrier:
                {
                    if (input.RuntimeBarrierExecutionEnabled)
                    {
                        TArray64<RHI::Barrier> resolved;
                        if (input.GraphForBarrierResolution && !cmd.Transitions.IsEmpty())
                            resolved = input.GraphForBarrierResolution->ResolveTransitionsToBarriers(std::span<const RenderGraph::ResourceTransition>(cmd.Transitions.GetData(), static_cast<sizet>(cmd.Transitions.Num())));
                        input.Context.IssueBarrierBatch(cmd.Barriers, std::span<const RHI::Barrier>(resolved.GetData(), static_cast<sizet>(resolved.Num())));
                    }
                    break;
                }
                case SubmissionCommand::Kind::Pass:
                {
                    if (!input.IsPassReachable(cmd.NodeName.ToView()))
                        break;

                    if (!cmd.NodePointer)
                        break;

                    if (LaunchProgressChannel::Active)
                        LaunchProgressChannel::Report({ "Drawing the world", commandIndex, input.SubmissionPlan.size() });
                    input.Context.BeginPass(cmd.NodeName.ToView());
                    // Always-on per-pass GPU timestamps (GL_TIMESTAMP pairs, so
                    // they coexist with the capture path's per-draw
                    // GL_TIME_ELAPSED scopes inside the pass). Resolved a few
                    // frames later by GPUPassTimerPool::BeginFrame; surfaced via
                    // the olo_perf_pass_timings MCP tool.
                    auto& gpuTimers = GPUPassTimerPool::GetInstance();
                    gpuTimers.BeginPass(cmd.NodeName.ToStdString());
                    // Name the pass in the backend's command stream. This is
                    // what makes a GPU-side diagnostic say WHICH pass: a
                    // RenderDoc/Nsight region, and — on Vulkan — the
                    // command-buffer label region the validation layer reports
                    // alongside an error. Issue #800 spent two phases
                    // narrowing a per-resize layout error by inference
                    // precisely because no such label existed. The backends
                    // no-op when the capability is absent.
                    // Scoped, not a bare push/pop pair: an Execute that
                    // throws past an unbalanced push leaves the label region
                    // open, and every later error is then attributed to this
                    // pass — the exact failure this label exists to prevent.
                    struct DebugGroupScope
                    {
                        explicit DebugGroupScope(std::string_view name)
                        {
                            RenderCommand::PushDebugGroup(0u, name);
                        }
                        ~DebugGroupScope()
                        {
                            RenderCommand::PopDebugGroup();
                        }
                        DebugGroupScope(const DebugGroupScope&) = delete;
                        DebugGroupScope& operator=(const DebugGroupScope&) = delete;
                        DebugGroupScope(DebugGroupScope&&) = delete;
                        DebugGroupScope& operator=(DebugGroupScope&&) = delete;
                    };
                    std::chrono::steady_clock::time_point executeStart{};
                    std::chrono::steady_clock::time_point executeEnd{};
                    {
#if defined(OLO_DEBUG) || defined(OLO_RELEASE)
                        ScopedPerformanceTimer scope(cmd.NodeName.GetData(), GetGlobalPerformanceProfiler(), false);
#endif
                        const DebugGroupScope debugGroup{ cmd.NodeName.ToView() };
                        const RGOutOfBand::ScopedActivePass activePass(input.OutOfBandLedger, cmd.NodeName.ToView());
                        const RenderTargetCopyLedger::ScopedPass copyPass(cmd.NodeName.ToView());
                        // Whatever this pass allocates lazily is attributed to it in the
                        // memory report (#1342); an owner scope inside the pass still wins.
                        const RendererMemoryOwnerScope memoryOwner(cmd.NodeName.ToView(), MemoryLifetime::PassOwned);
                        if (input.PassEntryPublication)
                            input.PassEntryPublication();
                        executeStart = std::chrono::steady_clock::now();
                        cmd.NodePointer->Execute(input.Context);
                        executeEnd = std::chrono::steady_clock::now();
                    }
                    gpuTimers.EndPass();
                    input.Context.EndPass();

                    const auto elapsedMs = std::chrono::duration<f64, std::milli>(executeEnd - executeStart).count();
                    timings.Add(ExecutionTiming{
                        .NodeName = cmd.NodeName,
                        .CpuMs = elapsedMs,
                    });

                    // Debug post-pass hook — fires after EndPass() but before
                    // the next pass begins. Lets debug tooling snapshot
                    // intermediate resource state (see RenderGraphFrameCapture).
                    if (input.PostPassHook && input.GraphForPostPassHook)
                    {
                        // A capture's clone is a diagnostic copy, not the pass's.
                        const RenderTargetCopyLedger::ScopedPass copyPass("<post-pass hook>");
                        input.PostPassHook(cmd.NodeName.ToView(), *input.GraphForPostPassHook);
                    }
                    break;
                }
            }
        }

        // A graph can end on either side of an edge. There is no following
        // boundary to force the last signal or wait out, and the runtime fence
        // objects below are intentionally scoped to this execution. Flush both
        // kinds here before those objects are released; later frame work resumes
        // in the backend's continuation command buffer.
        submitPendingFenceOps(/*includeWaitOnly=*/true);

        // Reuse the executor's timings after parallel recording has joined.
        // The timestamp identifies the graph, not the end of a worker job.
        if (LaunchProgressChannel::Active)
        {
            LaunchTimeline::Mark("graph_end");
            for (const auto& timing : timings)
                LaunchTimeline::ReportPass(timing.NodeName.ToView(), timing.CpuMs);
        }
        return timings;
    }
} // namespace OloEngine::RenderGraphPlanExecutor
