#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Mesh.h"

#include <span>
#include <unordered_map>

namespace OloEngine
{
    /// @brief Submits proxy bounding-box geometry into occlusion queries.
    ///
    /// During the occlusion query pass, for each object that needs a visibility
    /// test, this renders a scaled unit cube matching the object's AABB with
    /// color writes off and depth writes off. The GPU then records whether any
    /// fragments passed the depth test (i.e. the bounding box is visible).
    ///
    /// Proxy submissions are deferred via QueueBoundingBox() during scene
    /// traversal, then flushed via FlushQueuedQueries() at the end of the scene
    /// pass's colour draws, on every rendering path. That is the first point
    /// where the depth buffer is complete with and without a depth prepass: a
    /// flush ahead of the colour draws tested against a cleared buffer whenever
    /// no prepass ran, and everything passed (#1935).
    class OcclusionCuller
    {
      public:
        static OcclusionCuller& GetInstance();

        /// @brief Initialize resources (proxy cube mesh). Call once after GL context.
        void Initialize();

        /// @brief Release resources.
        void Shutdown();

        /// @brief Queue a bounding box for deferred occlusion query submission.
        /// Called during scene traversal. Does NOT draw immediately. Boxes queued for
        /// one query index are merged: an object's submesh draws share its query, and a
        /// query can be issued only once a frame.
        void QueueBoundingBox(u32 queryIndex, const BoundingBox& worldBounds);

        /// @brief A view begins its frame. Drops what was queued and never flushed (a view
        /// whose scene pass did not run). `viewer` is OcclusionViewerBounds of its camera.
        void BeginView(const BoundingBox& viewer);

        /// @brief The viewer of the view that began last.
        [[nodiscard]] const BoundingBox& GetViewer() const
        {
            return m_Viewer;
        }

        /// @brief The world box one draw of `mesh` adds to its object's query: the whole
        /// source, every submesh and every vertex a morph displaced included.
        [[nodiscard]] static BoundingBox BoundsOf(const Mesh& mesh, const glm::mat4& transform);

        struct PendingQuery
        {
            u32 QueryIndex = 0;
            BoundingBox Bounds;
        };

        /// @brief No more boxes for this view: the merged boxes to draw, padded
        /// (PadForOcclusionTest), without those the viewer is too close to
        /// (CanTestOcclusion). An object left out keeps being drawn. Valid until the
        /// next BeginView or QueueBoundingBox.
        [[nodiscard]] std::span<const PendingQuery> CloseQueue();

        /// @brief Execute all queued occlusion query proxy draws.
        /// Call AFTER the depth buffer is populated. Leaves the depth, colour-mask and
        /// culling state changed; the caller invalidates the dispatcher's state cache.
        void FlushQueuedQueries();

        bool IsInitialized() const
        {
            return m_Initialized;
        }

      private:
        OcclusionCuller() = default;

        void DiscardQueued();

        Ref<Mesh> m_ProxyCube;
        BoundingBox m_Viewer;
        TArray64<PendingQuery> m_PendingQueries;
        std::unordered_map<u32, i64> m_PendingByQuery; // query index -> m_PendingQueries slot
        bool m_Initialized = false;
    };
} // namespace OloEngine
