#include "OloEnginePCH.h"
#include "OloEngine/Renderer/ScenePipelineGate.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Shader.h"

#include <atomic>
#include <format>
#include <utility>

namespace OloEngine
{
    namespace
    {
        std::atomic<bool> s_EnabledByDefault{ false };

        [[nodiscard]] bool IsPending(const ScenePipelineGateProgram& program)
        {
            return !program.ShaderReady || program.State == PipelineContentState::Compiling;
        }
    } // namespace

    bool ScenePipelineGate::IsEnabled()
    {
        switch (Levers::ScenePipelineGate())
        {
            case Levers::Tristate::On:
                return true;
            case Levers::Tristate::Off:
                return false;
            case Levers::Tristate::Unset:
                break;
        }
        return IsEnabledByDefault();
    }

    void ScenePipelineGate::SetEnabledByDefault(const bool enabled)
    {
        s_EnabledByDefault.store(enabled, std::memory_order_relaxed);
    }

    bool ScenePipelineGate::IsEnabledByDefault()
    {
        return s_EnabledByDefault.load(std::memory_order_relaxed);
    }

    f64 ScenePipelineGate::GetTimeoutSeconds()
    {
        if (const auto seconds = Levers::ScenePipelineGateTimeoutSeconds())
            return static_cast<f64>(*seconds);
        return kDefaultTimeoutSeconds;
    }

    bool ScenePipelineGate::IsReady(const ScenePipelineGateSample& sample)
    {
        // A backend with no pipeline objects has nothing to wait for. A shader
        // that is still compiling has no pipeline requested yet, so it counts
        // as pending even there: but that only matters where pipelines exist.
        if (!sample.HasPipelineObjects)
            return true;
        if (!sample.DeclarationsPublished || sample.DeclaredPending != 0)
            return false;
        for (const ScenePipelineGateProgram& program : sample.Programs)
        {
            if (IsPending(program))
                return false;
        }
        return true;
    }

    ScenePipelineGateVerdict ScenePipelineGate::Decide(const ScenePipelineGateSample& sample, const f64 elapsedSeconds,
                                                       const f64 timeoutSeconds)
    {
        if (IsReady(sample))
            return ScenePipelineGateVerdict::Open;
        return elapsedSeconds >= timeoutSeconds ? ScenePipelineGateVerdict::TimedOut : ScenePipelineGateVerdict::Hold;
    }

    FString ScenePipelineGate::DescribePending(const ScenePipelineGateSample& sample)
    {
        std::string text;
        for (const ScenePipelineGateProgram& program : sample.Programs)
        {
            if (!IsPending(program))
                continue;
            if (!text.empty())
                text += ", ";
            text += std::format("{} ({})", program.Name.ToView(),
                                program.ShaderReady ? "pipeline compiling" : "shader compiling");
        }
        if (text.empty())
            text = "no scene program";
        if (!sample.DeclarationsPublished)
            text += "; the render passes have not published their declarations";
        text += std::format("; {} declared pipeline(s) not created yet", sample.DeclaredPending);
        return FString(text);
    }

    ScenePipelineHold::ScenePipelineHold(FString sceneName, SampleFn sample, const f64 timeoutSeconds,
                                         const f64 startSeconds)
        : m_SceneName(std::move(sceneName)), m_Sample(std::move(sample)), m_TimeoutSeconds(timeoutSeconds),
          m_StartSeconds(startSeconds)
    {
    }

    ScenePipelineGateVerdict ScenePipelineHold::Poll(const f64 nowSeconds)
    {
        if (m_Verdict != ScenePipelineGateVerdict::Hold)
            return m_Verdict;

        const ScenePipelineGateSample sample = m_Sample ? m_Sample() : ScenePipelineGateSample{};
        const f64 elapsed = nowSeconds - m_StartSeconds;
        m_Verdict = ScenePipelineGate::Decide(sample, elapsed, m_TimeoutSeconds);
        // A ready poll opens only after another: see the header. A backend
        // without pipeline objects has nothing that could still be on its way.
        if (m_Verdict == ScenePipelineGateVerdict::Open && sample.HasPipelineObjects && !m_ReadyOnce)
        {
            m_ReadyOnce = true;
            m_Verdict = ScenePipelineGateVerdict::Hold;
        }
        else if (m_Verdict == ScenePipelineGateVerdict::Hold)
        {
            m_ReadyOnce = false;
        }
        switch (m_Verdict)
        {
            case ScenePipelineGateVerdict::Hold:
                ++m_FramesHeld;
                break;
            case ScenePipelineGateVerdict::Open:
                m_HeldSeconds = elapsed;
                if (sample.HasPipelineObjects)
                {
                    OLO_CORE_INFO("[Runtime] '{}': its pipelines are ready after {:.0f} ms ({} frame(s) held); "
                                  "presenting it",
                                  m_SceneName.ToView(), elapsed * 1000.0, m_FramesHeld);
                }
                break;
            case ScenePipelineGateVerdict::TimedOut:
                m_HeldSeconds = elapsed;
                OLO_CORE_ERROR("[Runtime] '{}': pipelines still not ready after {:.1f} s ({} frame(s) held); "
                               "presenting it anyway, so its first frames will wait on the draw thread. Pending: {}. "
                               "OLO_SCENE_PIPELINE_GATE_TIMEOUT_S sets the limit",
                               m_SceneName.ToView(), elapsed, m_FramesHeld,
                               ScenePipelineGate::DescribePending(sample).ToView());
                break;
        }
        return m_Verdict;
    }

    ScenePipelineGateSample LiveScenePipelineSample(const TArray<Ref<Shader>>& programs)
    {
        const PipelineReadinessSnapshot readiness = RenderCommand::GetPipelineReadiness();
        ScenePipelineGateSample sample;
        sample.HasPipelineObjects =
            readiness.Model == PipelineReadinessModel::VulkanPipelineObjects && readiness.PrecacheEnabled;
        if (!sample.HasPipelineObjects)
            return sample;
        // The frame graph's own declarations, not any: the boot progress frame
        // and the environment bakes publish theirs at Init, before a graph
        // that started at 0x0 has a pass. Only the graph's content passes
        // declare lane targets.
        sample.DeclarationsPublished = readiness.DeclaredLaneTargets > 0;
        sample.DeclaredPending = readiness.DeclaredPending;
        for (const Ref<Shader>& shader : programs)
        {
            if (!shader)
                continue;
            ScenePipelineGateProgram program;
            program.Name = FString(shader->GetName());
            // A failed shader never becomes ready: waiting for it would hold
            // until the timeout for a draw that cannot happen.
            const ShaderCompilationStatus status = shader->GetCompilationStatus();
            program.ShaderReady = status == ShaderCompilationStatus::Ready || status == ShaderCompilationStatus::Failed;
            program.State = program.ShaderReady ? RenderCommand::GetContentPipelineState(shader->GetRHIHandle())
                                                : PipelineContentState::Unknown;
            sample.Programs.Add(std::move(program));
        }
        return sample;
    }
} // namespace OloEngine
