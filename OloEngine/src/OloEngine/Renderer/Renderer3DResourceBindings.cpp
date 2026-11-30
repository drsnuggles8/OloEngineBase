#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/gtc/epsilon.hpp>

namespace OloEngine
{
    auto Renderer3D::GetRenderStreamNode(RenderStreamType stream) -> CommandBufferRenderPass*
    {
        if (!s_Data.Pipeline)
        {
            return nullptr;
        }

        return s_Data.Pipeline->GetRenderStreamNode(stream);
    }

    Renderer3D::DecalVisibilityObservation Renderer3D::ObserveDecalVisibility(i32 entityID)
    {
        if (!HasInitialized() || entityID < 0)
            return {};

        if (!s_Data.DecalVisibilityQueriesInitialized)
        {
            RenderCommand::CreateQueries(RHI::QueryType::OcclusionAnySamples,
                                         s_Data.DecalReceiverIntersectionQueries);
            RenderCommand::CreateQueries(RHI::QueryType::OcclusionAnySamples,
                                         s_Data.DecalVisibilityQueries);
            s_Data.DecalVisibilityQueriesInitialized = true;
        }

        s_Data.DecalVisibilityTarget = entityID;
        s_Data.DecalVisibilityIdleFrames = 0;
        if (auto& active = s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer];
            !active.Submitted && !active.DrawIssued && !active.ReceiverQueryIssued && !active.QueryIssued)
            active.EntityID = entityID;

        if (s_Data.LastDecalVisibilityEntity == entityID)
            return s_Data.LastDecalVisibilityObservation;
        return {};
    }

    void Renderer3D::StopObservingDecalVisibility()
    {
        // The query objects stay: they are the renderer's, created once and
        // released with it. Only the target and what was seen of it go.
        s_Data.DecalVisibilityTarget = -1;
        s_Data.DecalVisibilityFrames = {};
        s_Data.LastDecalVisibilityEntity = -1;
        s_Data.LastDecalVisibilityObservation = {};
        s_Data.DecalVisibilityIdleFrames = 0;
    }

    void Renderer3D::AdvanceDecalVisibilityFrame()
    {
        const u32 completedIndex = s_Data.DecalVisibilityWriteBuffer;
        const auto& completed = s_Data.DecalVisibilityFrames[completedIndex];
        if (completed.EntityID >= 0)
        {
            DecalVisibilityObservation observation;
            observation.HasSample = true;
            observation.Submitted = completed.Submitted;
            observation.DrawIssued = completed.DrawIssued;
            // This targeted diagnostic deliberately permits the readback to
            // block. It is armed only by olo_render_why_not_visible and the
            // query belongs to the frame that just completed. An unreadable
            // query leaves its answer unknown rather than reading as zero.
            u64 samples = 0;
            if (completed.ReceiverQueryIssued && s_Data.DecalVisibilityQueriesInitialized &&
                RenderCommand::TryGetQueryResultU64(s_Data.DecalReceiverIntersectionQueries[completedIndex], samples))
            {
                observation.ReceiverIntersectionKnown = true;
                observation.ReceiverIntersectsProjection = samples != 0u;
            }
            if (completed.QueryIssued && s_Data.DecalVisibilityQueriesInitialized &&
                RenderCommand::TryGetQueryResultU64(s_Data.DecalVisibilityQueries[completedIndex], samples))
            {
                observation.FragmentResultKnown = true;
                observation.FragmentsSurvived = samples != 0u;
            }
            s_Data.LastDecalVisibilityEntity = completed.EntityID;
            s_Data.LastDecalVisibilityObservation = observation;
        }

        // Idle: stop drawing and reading for it, but keep the last sample,
        // so a caller that comes back later still gets what was seen (and
        // re-arms it by asking).
        if (s_Data.DecalVisibilityTarget >= 0 && ++s_Data.DecalVisibilityIdleFrames >= kDecalVisibilityIdleFrames)
        {
            s_Data.DecalVisibilityTarget = -1;
            s_Data.DecalVisibilityFrames = {};
            s_Data.DecalVisibilityIdleFrames = 0;
            s_Data.LastDecalVisibilityObservation.Retained = true;
            return;
        }

        s_Data.DecalVisibilityWriteBuffer = 1u - completedIndex;
        auto& next = s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer];
        next = {};
        next.EntityID = s_Data.DecalVisibilityTarget;
    }

    bool Renderer3D::IsDecalVisibilityObserved(i32 entityID)
    {
        return entityID == s_Data.DecalVisibilityTarget &&
               entityID == s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer].EntityID;
    }

    bool Renderer3D::BeginDecalVisibilityQuery(i32 entityID)
    {
        auto& active = s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer];
        if (entityID != s_Data.DecalVisibilityTarget || active.EntityID != entityID)
            return false;

        active.DrawIssued = true;
        if (!s_Data.DecalVisibilityQueriesInitialized || active.QueryIssued)
            return false;

        RenderCommand::BeginQuery(RHI::QueryType::OcclusionAnySamples,
                                  s_Data.DecalVisibilityQueries[s_Data.DecalVisibilityWriteBuffer]);
        active.QueryIssued = true;
        return true;
    }

    bool Renderer3D::BeginDecalReceiverIntersectionQuery(i32 entityID)
    {
        auto& active = s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer];
        if (entityID != s_Data.DecalVisibilityTarget || active.EntityID != entityID ||
            !s_Data.DecalVisibilityQueriesInitialized || active.ReceiverQueryIssued)
        {
            return false;
        }

        RenderCommand::BeginQuery(RHI::QueryType::OcclusionAnySamples,
                                  s_Data.DecalReceiverIntersectionQueries[s_Data.DecalVisibilityWriteBuffer]);
        active.ReceiverQueryIssued = true;
        return true;
    }

    void Renderer3D::EndDecalReceiverIntersectionQuery()
    {
        RenderCommand::EndQuery(RHI::QueryType::OcclusionAnySamples);
    }

    void Renderer3D::EndDecalVisibilityQuery()
    {
        RenderCommand::EndQuery(RHI::QueryType::OcclusionAnySamples);
    }

    void Renderer3D::SetRenderScale(f32 scale)
    {
        OLO_PROFILE_FUNCTION();
        if (!s_Data.RGraph)
        {
            return;
        }

        const glm::vec2 previousBounds = s_Data.RGraph->GetRenderScaleBounds();
        s_Data.RGraph->SetRenderScale(scale);
        // The retained occlusion pyramid holds last frame's depth in the old
        // corner; mapped through the new bounds it would cull against the wrong
        // texels, so a bounds change drops it until the next frame rebuilds it.
        if (glm::any(glm::epsilonNotEqual(previousBounds, s_Data.RGraph->GetRenderScaleBounds(), 1.0e-6f)))
        {
            s_Data.View.OcclusionHZBValid = false;
        }

        // Upload immediately so the DRS UBO reflects the new scale even if called
        // outside the normal `RenderPipeline::PrepareFrame(...)` path (e.g. from
        // the settings panel).
        const glm::vec2 bounds = s_Data.RGraph->GetRenderScaleBounds();
        s_Data.SceneEffectsGPU.DRSData.RenderScaleBounds = bounds;
        if (s_Data.SceneEffectsGPU.DRS)
        {
            s_Data.SceneEffectsGPU.DRS->SetData(&s_Data.SceneEffectsGPU.DRSData, DRSUBOData::GetSize());
        }
    }

    ShaderLibrary& Renderer3D::GetShaderLibrary()
    {
        return m_ShaderLibrary;
    }
} // namespace OloEngine
