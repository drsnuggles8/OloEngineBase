#pragma once

// =============================================================================
// McpEditorViewSnapshot -- the camera pose and the viewport size override an
// automation command borrows from the user's editor, and the way back.
//
// Restore() works after the request is over: a cancelled call may not marshal any
// more, so its cleanup runs from the game-thread queue, where the host may be gone.
// The snapshot therefore keeps copies of the context's functions and calls none of
// them once the context has expired.
//
// A command that moves the camera or resizes the viewport to stay there notes its
// request. One that arrives while the view is borrowed was answered with success, so
// it is what comes back, not the older state the borrower found.
// =============================================================================

#include "MCP/McpServer.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Task/NamedThreads.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>

namespace OloEngine::MCP
{
    // Main thread only, after the camera has moved. Not for a tool that puts the
    // camera back, and not for the user's mouse: a nudge during a capture starts
    // from the capture's pose, so there is no view of the user's to keep.
    inline void NoteCameraRequest(const EditorMcpContext& context)
    {
        if (!context.GetCameraPose)
            return;
        context.ViewRequests->Camera = context.GetCameraPose();
        ++context.ViewRequests->CameraCount;
    }

    // Main thread only. 0x0: the override was cleared.
    inline void NoteViewportRequest(const EditorMcpContext& context, glm::uvec2 size)
    {
        context.ViewRequests->Viewport = size;
        ++context.ViewRequests->ViewportCount;
    }

    // Main thread only. The view a capture is about to wait for: the camera as it
    // stands (`posed`: the caller just placed it) and the scene open now.
    [[nodiscard]] inline McpRenderedView RequestedView(const EditorMcpContext& context, bool posed)
    {
        McpRenderedView view;
        view.EditorCamera = context.GetCameraPose && (posed || !context.IsPlaying || !context.IsPlaying());
        if (view.EditorCamera)
            view.Pose = context.GetCameraPose();
        if (const Ref<Scene> scene = context.GetActiveScene ? context.GetActiveScene() : nullptr)
        {
            view.HasScene = true;
            view.SceneDrawn = WeakRef<Scene>(scene);
        }
        return view;
    }

    // Main thread only. Whether the frame shows what was asked for: the same live
    // scene through the same camera.
    [[nodiscard]] inline bool Shows(const McpRenderedView& rendered, const McpRenderedView& requested)
    {
        if (rendered.EditorCamera != requested.EditorCamera || rendered.HasScene != requested.HasScene)
            return false;
        if (requested.HasScene)
        {
            const Ref<Scene> wanted = requested.SceneDrawn.Lock();
            const Ref<Scene> drawn = rendered.SceneDrawn.Lock();
            if (!wanted || !drawn || wanted.get() != drawn.get())
                return false;
        }
        if (!requested.EditorCamera)
            return true;
        // The camera recomputes its position every update, so not bit-equal.
        constexpr f32 kTolerance = 1.0e-4f;
        const McpCameraPose& a = rendered.Pose;
        const McpCameraPose& b = requested.Pose;
        return glm::distance(a.Position, b.Position) <= kTolerance * std::max(1.0f, glm::length(b.Position)) &&
               std::abs(a.YawRadians - b.YawRadians) <= kTolerance && std::abs(a.PitchRadians - b.PitchRadians) <= kTolerance &&
               std::abs(a.FovDegrees - b.FovDegrees) <= kTolerance * std::max(1.0f, b.FovDegrees);
    }

    // Main thread only.
    class McpEditorViewSnapshot
    {
      public:
        // The camera pose alone, for a tool that moves nothing else.
        [[nodiscard]] static McpEditorViewSnapshot TakeCamera(const EditorMcpContext& context)
        {
            McpEditorViewSnapshot snapshot;
            snapshot.m_ContextAlive = context.Alive;
            snapshot.m_GetActiveScene = context.GetActiveScene;
            snapshot.m_Requests = context.ViewRequests;
            snapshot.m_CameraCount = context.ViewRequests->CameraCount;
            snapshot.m_ViewportCount = context.ViewRequests->ViewportCount;
            if (context.GetCameraPose && context.RestoreCameraPose)
            {
                snapshot.m_Pose = context.GetCameraPose();
                snapshot.m_RestoreCameraPose = context.RestoreCameraPose;
            }
            return snapshot;
        }

        [[nodiscard]] static McpEditorViewSnapshot Take(const EditorMcpContext& context)
        {
            McpEditorViewSnapshot snapshot = TakeCamera(context);
            if (context.SetViewportSizeOverride)
            {
                snapshot.m_SetViewportSizeOverride = context.SetViewportSizeOverride;
                if (context.GetViewportSizeOverride)
                    snapshot.m_ViewportOverride = context.GetViewportSizeOverride();
            }
            return snapshot;
        }

        // Does nothing for a default-constructed snapshot: nothing was borrowed.
        void Restore() const
        {
            if (m_ContextAlive.expired())
                return;
            if (m_Pose)
                m_RestoreCameraPose(m_Requests->CameraCount == m_CameraCount ? *m_Pose : m_Requests->Camera);
            if (m_SetViewportSizeOverride)
            {
                // 0x0 clears the override: there was none.
                const glm::uvec2 size = m_Requests->ViewportCount == m_ViewportCount ? m_ViewportOverride : m_Requests->Viewport;
                m_SetViewportSizeOverride(size.x, size.y);
            }
        }

        // The scene open now, or null when there is none or the editor is gone.
        [[nodiscard]] Ref<Scene> GetActiveScene() const
        {
            if (m_ContextAlive.expired() || !m_GetActiveScene)
                return nullptr;
            return m_GetActiveScene();
        }

      private:
        std::weak_ptr<const bool> m_ContextAlive;
        std::function<Ref<Scene>()> m_GetActiveScene;
        std::shared_ptr<const McpViewRequests> m_Requests;
        u64 m_CameraCount = 0;
        u64 m_ViewportCount = 0;
        std::optional<McpCameraPose> m_Pose;
        std::function<void(const McpCameraPose&)> m_RestoreCameraPose;
        glm::uvec2 m_ViewportOverride{ 0u, 0u };
        std::function<void(u32, u32)> m_SetViewportSizeOverride;
    };

    // The error path of a tool that borrowed the view: any thread, any reason the
    // call ended. A cancelled call may not marshal, so its restore is queued for the
    // game thread instead. Shared, because the job that takes the snapshot can itself
    // still be queued when this is called; the queue is FIFO, so it runs first.
    inline void RestoreEditorView(IAutomationHost& host, const std::shared_ptr<const McpEditorViewSnapshot>& view) noexcept
    {
        try
        {
            (void)host.MarshalRead([view]() -> nlohmann::json
                                   {
                view->Restore();
                return nlohmann::json::object(); });
            return;
        }
        catch (...)
        {
        }
        try
        {
            Tasks::EnqueueGameThreadTask([view]
                                         {
                try
                {
                    view->Restore();
                }
                catch (...)
                {
                    OLO_CORE_ERROR("[MCP] The editor camera could not be restored after a failed call");
                } }, "McpEditorViewRestore");
        }
        catch (...)
        {
            OLO_CORE_ERROR("[MCP] The editor camera could not be restored after a failed call");
        }
    }
} // namespace OloEngine::MCP
