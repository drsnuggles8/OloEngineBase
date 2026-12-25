#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

namespace OloEngine
{
    /// @brief Pool of GPU occlusion query objects for visibility testing.
    ///
    /// One query object per index. BeginFrame polls the queries that are in
    /// flight and never waits: an answer is taken on whichever later frame the
    /// GPU delivers it, and the index is not issued again until then. A ring
    /// that assumed one frame of latency read "not available" as "visible" for
    /// every query of a GPU running two frames behind.
    class OcclusionQueryPool
    {
      public:
        // The pool of the ACTIVE scene view (ADR 0026): Renderer3D selects it
        // when it activates a view, on the render thread, outside any scene.
        static OcclusionQueryPool& GetInstance();
        // View 0 is the main view, whose pool always exists. Another view's is
        // created the first time it is selected and lives until ReleaseView,
        // which deletes its queries (call it while the device is alive).
        static void SetActiveView(u64 view);
        static void ReleaseView(u64 view);

        /// @brief Allocate query objects. Call once after the device is valid.
        void Initialize(u32 maxQueries = 1024);

        /// @brief Delete all query objects.
        void Shutdown();

        /// @brief Begin frame `frame` (OcclusionStateManager's number): take every answer
        /// that has arrived.
        void BeginFrame(u32 frame);

        /// @brief Start the query `queryIndex` over a box drawn as `testedBounds`.
        /// @return False when the pool cannot issue it (not active, out of range, or still
        /// in flight); the caller then draws nothing and does not call EndQuery.
        [[nodiscard]] bool BeginQuery(u32 queryIndex, const BoundingBox& testedBounds);

        /// @brief Stop the current occlusion query.
        void EndQuery() const;

        /// @brief End the current frame of occlusion queries.
        void EndFrame();

        /// @brief Drop every answer, including those still to come: the world they were
        /// asked about is gone.
        void ForgetResults();

        /// @brief What is known about `queryIndex`. An index out of range is unknown.
        [[nodiscard]] const OcclusionQueryState& GetQuery(u32 queryIndex) const;

        /// @brief The query object to gate a draw on, for conditional rendering.
        ///
        /// Only a query that is in flight has one: it was issued in an earlier frame
        /// and has not been read. A gated draw can hold the answer back until that draw
        /// has run (radeonsi), so do not gate on one query frame after frame:
        /// ResolveOcclusion decides which draws are gated. RHI::NullResource otherwise, so a draw can never be
        /// gated on a query that was not issued. The identity matters: a Shutdown() +
        /// Initialize() in between frees the native names, and GL may hand one of them
        /// back to an unrelated query (issue #691).
        [[nodiscard]] RHI::ResourceHandle GetQueryHandle(u32 queryIndex) const;

        /// @brief Queries issued since BeginFrame.
        [[nodiscard]] u32 GetIssuedQueryCount() const
        {
            return m_IssuedQueryCount;
        }

        /// @brief Answers read back by the last BeginFrame.
        [[nodiscard]] u32 GetReadQueryCount() const
        {
            return m_ReadQueryCount;
        }

        /// @brief Whether the pool has been initialized.
        bool IsInitialized() const
        {
            return m_Initialized;
        }

        /// @brief Whether queries are currently active (between BeginFrame/EndFrame).
        bool IsActive() const
        {
            return m_Active;
        }

        u32 GetMaxQueries() const
        {
            return static_cast<u32>(m_Queries.Num());
        }

        /// An answer this many frames late is given up on. A submission that never ran
        /// (a lost frame) would otherwise keep its index in flight, and an occluded
        /// object could then never be re-tested.
        static constexpr u32 kGiveUpAfterFrames = 16;

      private:
        OcclusionQueryPool() = default;
        ~OcclusionQueryPool();
        OcclusionQueryPool(const OcclusionQueryPool&) = delete;
        OcclusionQueryPool& operator=(const OcclusionQueryPool&) = delete;

        TArray64<RHI::ResourceHandle> m_QueryObjects;
        TArray64<OcclusionQueryState> m_Queries;
        TArray64<u32> m_InFlight; // indices, so BeginFrame polls only what was issued

        u32 m_Frame = 0;
        u32 m_IssuedQueryCount = 0;
        u32 m_ReadQueryCount = 0;
        bool m_Initialized = false;
        bool m_Active = false;
    };
} // namespace OloEngine
