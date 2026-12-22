#include "OloEnginePCH.h"
#include "OcclusionCuller.h"
#include "OcclusionQueryPool.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"

#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine
{
    OcclusionCuller& OcclusionCuller::GetInstance()
    {
        static OcclusionCuller instance;
        return instance;
    }

    void OcclusionCuller::Initialize()
    {
        OLO_PROFILE_FUNCTION();
        if (m_Initialized)
            return;

        m_ProxyCube = MeshPrimitives::CreateCube();
        if (!m_ProxyCube)
        {
            OLO_CORE_ERROR("OcclusionCuller: Failed to create proxy cube mesh");
            return;
        }

        m_Initialized = true;
        OLO_CORE_INFO("OcclusionCuller: Initialized with proxy cube mesh");
    }

    void OcclusionCuller::Shutdown()
    {
        OLO_PROFILE_FUNCTION();
        m_ProxyCube.Reset();
        DiscardQueued();
        m_Initialized = false;
    }

    void OcclusionCuller::QueueBoundingBox(u32 queryIndex, const BoundingBox& worldBounds)
    {
        const auto [slot, inserted] = m_PendingByQuery.try_emplace(queryIndex, m_PendingQueries.Num());
        if (inserted)
            m_PendingQueries.Add({ queryIndex, worldBounds });
        else
            m_PendingQueries[slot->second].Bounds = m_PendingQueries[slot->second].Bounds.Union(worldBounds);
    }

    void OcclusionCuller::DiscardQueued()
    {
        m_PendingQueries.Reset();
        m_PendingByQuery.clear();
    }

    void OcclusionCuller::FlushQueuedQueries()
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Initialized || !m_ProxyCube || m_PendingQueries.IsEmpty())
            return;

        auto& queryPool = OcclusionQueryPool::GetInstance();
        if (!queryPool.IsActive())
        {
            DiscardQueued();
            return;
        }

        // Everything the queries need, before any state changes: an early return
        // below the colour mask would leave it at all-false for the next pass.
        auto proxyShader = Renderer3D::GetShaderLibrary().Get("OcclusionProxy");
        auto instanceBuffer = Renderer3D::GetModelInstanceBuffer();
        if (!proxyShader || !instanceBuffer)
        {
            if (static bool s_Warned = false; !s_Warned)
            {
                s_Warned = true;
                OLO_CORE_WARN("OcclusionCuller: {} not available, so occlusion culling tests nothing and culls "
                              "nothing. Warned once.",
                              proxyShader ? "the model instance buffer" : "the OcclusionProxy shader");
            }
            DiscardQueued();
            return;
        }

        auto& api = RenderCommand::GetRendererAPI();

        // Set up deterministic render state for query pass
        api.SetColorMask(false, false, false, false);
        api.SetDepthMask(false);
        api.SetDepthTest(true);
        api.SetDepthFunc(RHI::CompareOp::LessOrEqual);
        api.SetBlendState(false);
        api.DisableCulling();
        api.DisableStencilTest();
        api.DisableScissorTest();

        proxyShader->Bind();

        for (const auto& pending : m_PendingQueries)
        {
            // Test a slightly larger box than was asked about: the answer then also
            // covers an object that drifts a little before it is read, and a box that
            // is hidden with a margin is hidden without one.
            const glm::vec3 pad = pending.Bounds.GetSize() * 0.05f + 0.001f;
            const BoundingBox tested(pending.Bounds.Min - pad, pending.Bounds.Max + pad);

            // Compute model matrix to scale/translate unit cube [-0.5,0.5]^3 to match AABB
            glm::vec3 center = tested.GetCenter();
            glm::vec3 extent = tested.GetSize();

            glm::mat4 model = glm::translate(glm::mat4(1.0f), center);
            model = glm::scale(model, extent);

            // Camera-relative (issue #429): the proxy is drawn with the shared
            // (now relative) camera UBO against the relative-rendered scene depth
            // buffer, so its world model matrix must be shifted by the render
            // origin or the query tests occlusion at the wrong depth far from
            // origin. No-op at the origin.
            model = MakeModelRelative(model, Renderer3D::GetRenderOrigin());

            // OcclusionProxy shader reads u_Model from the InstanceBuffer SSBO
            // at binding 15 via InstanceBlock_Vertex.glsl. Push a single
            // instance per query; proxies have no motion history so
            // PrevTransform aliases Transform (zero velocity).
            InstanceData inst;
            inst.Transform = model;
            inst.InitializePlacement();
            inst.EntityID = -1;
            const std::span<const InstanceData> oneInstance(&inst, 1);
            instanceBuffer->Upload(oneInstance);
            instanceBuffer->Bind();

            // Issue the query: draw the box between Begin/EndQuery
            if (!queryPool.BeginQuery(pending.QueryIndex, tested))
                continue;
            RenderCommand::DrawIndexedRaw(
                m_ProxyCube->GetVertexArray()->GetRHIHandle(),
                m_ProxyCube->GetIndexCount());
            queryPool.EndQuery();
        }

        // Restore default state
        api.SetColorMask(true, true, true, true);
        api.SetDepthMask(true);
        api.SetDepthFunc(RHI::CompareOp::Less);

        DiscardQueued();
    }
} // namespace OloEngine
