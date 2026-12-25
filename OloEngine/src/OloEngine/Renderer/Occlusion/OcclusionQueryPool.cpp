#include "OloEnginePCH.h"
#include "OcclusionQueryPool.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/RenderCommand.h"

#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        // One pool per scene view (ADR 0026): visibility is a view's, and two
        // views sharing a pool would each read the other's answers. Raw pointers because the
        // destructor is private; ReleaseView is the only owner.
        struct ViewPools
        {
            std::unordered_map<u64, OcclusionQueryPool*> Extra;
            OcclusionQueryPool* Active = nullptr; // null: the main view's
        };

        ViewPools& Pools()
        {
            static ViewPools pools;
            return pools;
        }
    } // namespace

    OcclusionQueryPool& OcclusionQueryPool::GetInstance()
    {
        static OcclusionQueryPool mainView;
        OcclusionQueryPool* active = Pools().Active;
        return active ? *active : mainView;
    }

    void OcclusionQueryPool::SetActiveView(u64 view)
    {
        ViewPools& pools = Pools();
        if (view == 0)
        {
            pools.Active = nullptr;
            return;
        }
        OcclusionQueryPool*& pool = pools.Extra[view];
        if (!pool)
            pool = new OcclusionQueryPool();
        pools.Active = pool;
    }

    void OcclusionQueryPool::ReleaseView(u64 view)
    {
        ViewPools& pools = Pools();
        const auto it = pools.Extra.find(view);
        if (it == pools.Extra.end())
            return;
        if (pools.Active == it->second)
            pools.Active = nullptr;
        it->second->Shutdown();
        delete it->second;
        pools.Extra.erase(it);
    }

    OcclusionQueryPool::~OcclusionQueryPool()
    {
        OLO_CORE_ASSERT(!m_Initialized, "OcclusionQueryPool::~OcclusionQueryPool: Shutdown() was not called before destruction!");
    }

    void OcclusionQueryPool::Initialize(u32 maxQueries)
    {
        OLO_PROFILE_FUNCTION();
        if (m_Initialized)
            return;

        m_QueryObjects.SetNum(static_cast<i64>(maxQueries));
        RenderCommand::CreateQueries(RHI::QueryType::OcclusionAnySamples,
                                     { m_QueryObjects.GetData(), static_cast<sizet>(m_QueryObjects.Num()) });
        m_Queries.Init(OcclusionQueryState{}, static_cast<i64>(maxQueries));
        m_InFlight.Reset();
        m_IssuedQueryCount = 0;
        m_ReadQueryCount = 0;
        m_Initialized = true;

        OLO_CORE_INFO("OcclusionQueryPool: Initialized with {} queries", maxQueries);
    }

    void OcclusionQueryPool::Shutdown()
    {
        OLO_PROFILE_FUNCTION();
        if (!m_Initialized)
            return;

        if (!m_QueryObjects.IsEmpty())
            RenderCommand::DeleteQueries({ m_QueryObjects.GetData(), static_cast<sizet>(m_QueryObjects.Num()) });
        m_QueryObjects.Reset();
        m_Queries.Reset();
        m_InFlight.Reset();
        m_Initialized = false;
        m_Active = false;

        OLO_CORE_INFO("OcclusionQueryPool: Shutdown");
    }

    void OcclusionQueryPool::BeginFrame(u32 frame)
    {
        OLO_PROFILE_FUNCTION();
        if (!m_Initialized)
            return;

        m_Frame = frame;
        m_IssuedQueryCount = 0;
        m_ReadQueryCount = 0;
        m_Active = true;

        i64 kept = 0;
        for (i64 i = 0; i < m_InFlight.Num(); ++i)
        {
            const u32 index = m_InFlight[i];
            OcclusionQueryState& query = m_Queries[index];
            if (RenderCommand::IsQueryResultAvailable(m_QueryObjects[index]))
            {
                query.HasResult = true;
                query.Visible = RenderCommand::GetQueryResultU32(m_QueryObjects[index]) != 0u;
                query.IssuedFrame = query.InFlightFrame;
                query.TestedBounds = query.InFlightBounds;
                query.InFlight = false;
                ++m_ReadQueryCount;
            }
            else if (frame - query.InFlightFrame > kGiveUpAfterFrames)
            {
                query = OcclusionQueryState{}; // unknown, which draws the object
            }
            else
            {
                m_InFlight[kept++] = index;
            }
        }
        m_InFlight.SetNum(kept, EAllowShrinking::No);
    }

    bool OcclusionQueryPool::BeginQuery(u32 queryIndex, const BoundingBox& testedBounds)
    {
        OLO_PROFILE_FUNCTION();
        if (!m_Active || queryIndex >= GetMaxQueries() || m_Queries[queryIndex].InFlight)
            return false;

        RenderCommand::BeginQuery(RHI::QueryType::OcclusionAnySamples, m_QueryObjects[queryIndex]);
        OcclusionQueryState& query = m_Queries[queryIndex];
        query.InFlight = true;
        query.InFlightFrame = m_Frame;
        query.InFlightBounds = testedBounds;
        m_InFlight.Add(queryIndex);
        ++m_IssuedQueryCount;
        return true;
    }

    void OcclusionQueryPool::EndQuery() const
    {
        OLO_PROFILE_FUNCTION();
        RenderCommand::EndQuery(RHI::QueryType::OcclusionAnySamples);
    }

    void OcclusionQueryPool::EndFrame()
    {
        OLO_PROFILE_FUNCTION();
        m_Active = false;
    }

    void OcclusionQueryPool::ForgetResults()
    {
        for (OcclusionQueryState& query : m_Queries)
        {
            query.HasResult = false;
            // Frame 0 is before every object's first frame, so the answer of a
            // query still in flight is ignored when it arrives.
            query.InFlightFrame = 0;
        }
    }

    const OcclusionQueryState& OcclusionQueryPool::GetQuery(u32 queryIndex) const
    {
        static const OcclusionQueryState s_Unknown{};
        return queryIndex < GetMaxQueries() ? m_Queries[queryIndex] : s_Unknown;
    }

    RHI::ResourceHandle OcclusionQueryPool::GetQueryHandle(u32 queryIndex) const
    {
        OLO_PROFILE_FUNCTION();
        if (!GetQuery(queryIndex).InFlight)
            return RHI::NullResource;
        return m_QueryObjects[queryIndex];
    }
} // namespace OloEngine
