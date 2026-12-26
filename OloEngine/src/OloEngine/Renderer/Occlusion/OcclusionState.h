#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"

#include <glm/glm.hpp>

#include <unordered_map>

namespace OloEngine
{
    /// Number of consecutive invisible frames before re-testing an occluded object.
    /// Shared between ResolveOcclusion and tests.
    inline constexpr u32 kOcclusionRetestInterval = 4;

    /// @brief What the query pool knows about one query index.
    ///
    /// A result is about the BOX that was drawn, not about the object that asked:
    /// `TestedBounds` says where, `IssuedFrame` says when.
    struct OcclusionQueryState
    {
        // The last answer read back.
        bool HasResult = false;
        bool Visible = true;
        u32 IssuedFrame = 0;
        BoundingBox TestedBounds;
        // A query issued and not read back yet. It is never issued again before
        // its answer arrives, however many frames the GPU is behind.
        bool InFlight = false;
        u32 InFlightFrame = 0;
        BoundingBox InFlightBounds;
    };

    /// @brief Per-object visibility state for temporal occlusion culling.
    ///
    /// One object owns one query, shared by every submesh draw of the object, and
    /// takes one verdict per frame, whichever of its draws asks first.
    struct OcclusionState
    {
        u32 QueryIndex = UINT32_MAX; // Index into OcclusionQueryPool (UINT32_MAX = unassigned)
        bool WasVisible = true;      // The last answer that applies to this object
        u32 InvisibleFrameCount = 0; // Consecutive frames this object was occluded
        u32 LastTestedFrame = 0;     // Frame this object last took its verdict in
        // The first frame of the unbroken run of frames this object has been
        // resolved in with the viewer outside its box. An older answer predates a
        // gap (off screen, the viewer inside the box, culling switched off) and is
        // ignored.
        u32 TrackedSinceFrame = 0;
        // This frame's draws of the object add their boxes to a new query.
        bool TestThisFrame = false;
    };

    /// @brief What one draw of an object does this frame.
    struct OcclusionVerdict
    {
        bool Culled = false;    // Skip the draw
        bool QueueTest = false; // Add the draw's box to the object's query (culled or not)
        bool GateOnGPU = false; // Last frame's query covers this draw: let the GPU gate it
    };

    [[nodiscard]] inline bool ContainsBounds(const BoundingBox& outer, const BoundingBox& inner)
    {
        return glm::all(glm::lessThanEqual(outer.Min, inner.Min)) && glm::all(glm::greaterThanEqual(outer.Max, inner.Max));
    }

    /// @brief The box that is drawn for `bounds`: slightly larger than what was asked
    /// about. The answer then also covers an object that drifts a little before it is
    /// read, and a box that is hidden with a margin is hidden without one.
    [[nodiscard]] inline BoundingBox PadForOcclusionTest(const BoundingBox& bounds)
    {
        const glm::vec3 pad = bounds.GetSize() * 0.05f + 0.001f;
        return BoundingBox(bounds.Min - pad, bounds.Max + pad);
    }

    /// @brief The world box of the eye and the near plane's rectangle. Matrices in the
    /// engine's GL convention (near at NDC z = -1), perspective or orthographic.
    [[nodiscard]] inline BoundingBox OcclusionViewerBounds(const glm::mat4& view, const glm::mat4& projection)
    {
        const glm::mat4 viewToWorld = glm::inverse(view);
        const glm::mat4 clipToView = glm::inverse(projection);
        const glm::vec3 eye(viewToWorld[3]);
        BoundingBox viewer(eye, eye);
        for (const glm::vec2 corner : { glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(-1.0f, 1.0f), glm::vec2(1.0f, 1.0f) })
        {
            const glm::vec4 inView = clipToView * glm::vec4(corner, -1.0f, 1.0f);
            const glm::vec3 inWorld(viewToWorld * glm::vec4(glm::vec3(inView) / inView.w, 1.0f));
            viewer = viewer.Union(BoundingBox(inWorld, inWorld));
        }
        return viewer;
    }

    /// @brief Whether drawing `tested` can answer anything for this viewer.
    ///
    /// The near plane clips the front of a box that reaches it, and what is left is
    /// the inside of its back, behind everything the box holds: it reads as hidden
    /// whatever is visible. Ask about the box that is DRAWN: two boxes that each
    /// clear the viewer can have a union that does not.
    [[nodiscard]] inline bool CanTestOcclusion(const BoundingBox& tested, const BoundingBox& viewer)
    {
        constexpr f32 kMargin = 0.01f;
        return glm::any(glm::lessThan(tested.Max + kMargin, viewer.Min)) ||
               glm::any(glm::greaterThan(tested.Min - kMargin, viewer.Max));
    }

    /// @brief The occlusion rule, for one draw of the object `state` belongs to.
    ///
    /// Pure apart from `state`: no GPU, so the rule is tested on the CPU. The draw
    /// is culled only when an answer newer than the object's last gap says the
    /// tested box was hidden AND that box contains this draw's `bounds`. A draw
    /// outside it (another LOD level, an authored proxy that reaches past the base
    /// mesh, a mesh that entered the frustum, a moved object) is drawn (#1933).
    /// An answer about a box the viewer has entered since is dropped for good: no new
    /// query replaces it from in there, and it says nothing once the viewer is out.
    ///
    /// A draw is gated only on the query of the frame before. Mesa's radeonsi calls an
    /// answer available once the query's buffer is idle, and a gated draw uses that
    /// buffer: gated on every frame until its answer arrived, a query never got one
    /// (#2106). The gate would also have discarded draws on an ever older answer.
    [[nodiscard]] inline OcclusionVerdict ResolveOcclusion(OcclusionState& state, u32 frame,
                                                           const OcclusionQueryState& query, const BoundingBox& bounds,
                                                           const BoundingBox& viewer)
    {
        if (state.LastTestedFrame != frame)
        {
            const bool entered = (query.HasResult && !CanTestOcclusion(query.TestedBounds, viewer)) ||
                                 (query.InFlight && !CanTestOcclusion(query.InFlightBounds, viewer));
            if (state.TrackedSinceFrame == 0 || frame - state.LastTestedFrame > 1u || entered)
                state.TrackedSinceFrame = frame;
            state.LastTestedFrame = frame;

            state.WasVisible = !query.HasResult || query.IssuedFrame < state.TrackedSinceFrame || query.Visible;
            state.InvisibleFrameCount = state.WasVisible ? 0u : state.InvisibleFrameCount + 1u;
            // A visible object is tested every frame, so it can become occluded; an
            // occluded one periodically, so it can come back.
            state.TestThisFrame =
                !query.InFlight && (state.WasVisible || state.InvisibleFrameCount % kOcclusionRetestInterval == 0u);
        }

        OcclusionVerdict verdict;
        verdict.Culled = !state.WasVisible && ContainsBounds(query.TestedBounds, bounds);
        verdict.QueueTest = state.TestThisFrame;
        verdict.GateOnGPU = !verdict.Culled && query.InFlight && query.InFlightFrame + 1u == frame &&
                            query.InFlightFrame >= state.TrackedSinceFrame &&
                            ContainsBounds(query.InFlightBounds, bounds);
        return verdict;
    }

    /// @brief Manages per-object occlusion visibility state across frames.
    ///
    /// Maps entity/object IDs to their OcclusionState, and provides
    /// a free-list for query index assignment from the OcclusionQueryPool.
    ///
    /// Thread-safety: All public methods must be called from the main render
    /// thread only. The manager is accessed during BeginScene (BeginFrame,
    /// Clear, SetMaxQueries) and by Renderer3D::ResolveMeshOcclusion
    /// (GetOrCreate, AllocateQueryIndex), which SubmitMeshesParallel runs on the
    /// calling thread before any worker starts.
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

        /// @brief Advance to the next frame, and drop objects nothing has resolved for
        /// kForgetAfterFrames frames: a destroyed entity never says so, and its
        /// query index would otherwise be lost to the pool.
        void BeginFrame();
        static constexpr u32 kForgetAfterFrames = 120;

      private:
        OcclusionStateManager() = default;

        std::unordered_map<u64, OcclusionState> m_States;
        TArray64<u32> m_FreeQueryIndices;
        u32 m_MaxQueries = 0;
        u32 m_NextQueryIndex = 0;
        u32 m_CurrentFrame = 0;
    };
} // namespace OloEngine
