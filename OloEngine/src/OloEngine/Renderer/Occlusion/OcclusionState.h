#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"

#include <unordered_map>
#include <vector>

namespace OloEngine
{
    /// Number of consecutive invisible frames before re-testing an occluded object.
    /// Shared between Renderer3D::DrawMesh and tests.
    inline constexpr u32 kOcclusionRetestInterval = 4;

    /// @brief Per-object visibility state for temporal occlusion culling.
    ///
    /// Tracks whether an object was visible in recent frames, its assigned
    /// query index in the OcclusionQueryPool, and a frame counter for
    /// temporal coherence (re-test after N invisible frames).
    struct OcclusionState
    {
        u32 QueryIndex = UINT32_MAX; // Index into OcclusionQueryPool (UINT32_MAX = unassigned)
        bool WasVisible = true;      // Result from previous frame's query
        u32 InvisibleFrameCount = 0; // Consecutive frames this object was occluded
        u32 LastTestedFrame = 0;     // Frame number of last occlusion test
        // The LOD level whose bounds the pending query result was tested with, and the
        // frame the entity last switched level. A result tested on another level's
        // bounds (an authored proxy can reach outside the base) says nothing about
        // this one, so for that frame the object is treated as visible (#1933).
        i32 QueriedLODIndex = -1;
        u32 LevelChangedFrame = UINT32_MAX;
    };

    /// @brief Manages per-object occlusion visibility state across frames.
    ///
    /// Maps entity/object IDs to their OcclusionState, and provides
    /// a free-list for query index assignment from the OcclusionQueryPool.
    ///
    /// Thread-safety: All public methods must be called from the main render
    /// thread only. The manager is accessed during BeginScene (BeginFrame,
    /// Clear, SetMaxQueries) and DrawMesh (GetOrCreate, Has, AllocateQueryIndex),
    /// both of which execute on the main thread.
    class OcclusionStateManager
    {
      public:
        // The manager of the ACTIVE scene view (ADR 0026); see
        // OcclusionQueryPool::SetActiveView.
        static OcclusionStateManager& GetInstance();
        static void SetActiveView(u64 view);
        static void ReleaseView(u64 view);

        /// @brief Reset all state. Called on scene change.
        void Clear();

        /// @brief Get or create occlusion state for an object.
        OcclusionState& GetOrCreate(u64 objectID);

        /// @brief Check if an object has occlusion state.
        bool Has(u64 objectID) const;

        /// @brief Remove occlusion state for a destroyed object.
        void Remove(u64 objectID);

        /// @brief Allocate the next available query index from the pool.
        /// @return A valid query index, or UINT32_MAX if pool is exhausted.
        u32 AllocateQueryIndex();

        /// @brief Return a query index to the free list.
        void FreeQueryIndex(u32 index);

        /// @brief Set the maximum number of query indices available.
        void SetMaxQueries(u32 max);

        /// @brief Get the current frame number (incremented each BeginFrame).
        u32 GetCurrentFrame() const
        {
            return m_CurrentFrame;
        }

        /// @brief Advance to the next frame.
        void BeginFrame();

      private:
        OcclusionStateManager() = default;

        std::unordered_map<u64, OcclusionState> m_States;
        TArray64<u32> m_FreeQueryIndices;
        u32 m_MaxQueries = 0;
        u32 m_NextQueryIndex = 0;
        u32 m_CurrentFrame = 0;
    };
} // namespace OloEngine
