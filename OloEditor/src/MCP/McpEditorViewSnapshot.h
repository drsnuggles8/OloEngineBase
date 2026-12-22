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
// it is what comes back, not the older state the borrower found. Borrows can overlap
// and end in any order: one that ends under a later one leaves the view alone and
// hands over what it would have put back.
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
#include <utility>
#include <vector>

namespace OloEngine::MCP
{
    namespace Detail
    {
        // The oldest hold on `field` (after `after`, when given), or null. Drops the
        // holds whose tool is gone.
        template<typename T>
        [[nodiscard]] std::shared_ptr<McpViewBorrow> FirstBorrow(McpViewBorrows& borrows, std::optional<T> McpViewBorrow::* field,
                                                                 const McpViewBorrow* after = nullptr)
        {
            std::erase_if(borrows.Active, [](const std::weak_ptr<McpViewBorrow>& borrow)
                          { return borrow.expired(); });
            bool passed = after == nullptr;
            for (const std::weak_ptr<McpViewBorrow>& entry : borrows.Active)
            {
                const std::shared_ptr<McpViewBorrow> borrow = entry.lock();
                if (passed && borrow && (*borrow.*field))
                    return borrow;
                passed = passed || borrow.get() == after;
            }
            return nullptr;
        }

        // Ends `borrow`'s hold on `field`. Returns what to put back now, or nothing
        // when a later hold took that over.
        template<typename T>
        [[nodiscard]] std::optional<T> EndBorrow(McpViewBorrows& borrows, McpViewBorrow& borrow, std::optional<T> McpViewBorrow::* field)
        {
            std::optional<T> found = std::exchange(borrow.*field, std::nullopt);
            if (!found)
                return std::nullopt;
            if (const auto later = FirstBorrow(borrows, field, &borrow))
            {
                *later.*field = *found;
                return std::nullopt;
            }
            return found;
        }
    } // namespace Detail

    // Main thread only, after the camera has moved. Not for a tool that puts the
    // camera back, and not for the user's mouse: a nudge during a capture starts
    // from the capture's pose, so there is no view of the user's to keep.
    inline void NoteCameraRequest(const EditorMcpContext& context)
    {
        if (!context.GetCameraPose)
            return;
        if (const auto oldest = Detail::FirstBorrow(*context.ViewBorrows, &McpViewBorrow::Camera))
            oldest->Camera = context.GetCameraPose();
    }

    // Main thread only. 0x0: the override was cleared.
    inline void NoteViewportRequest(const EditorMcpContext& context, glm::uvec2 size)
    {
        if (const auto oldest = Detail::FirstBorrow(*context.ViewBorrows, &McpViewBorrow::Viewport))
            oldest->Viewport = size;
    }

    // Main thread only. The scene open now, through the editor camera as it stands or
    // (`editorCamera` false) through the running game's own.
    [[nodiscard]] inline McpRenderedView CurrentView(const EditorMcpContext& context, bool editorCamera)
    {
        McpRenderedView view;
        view.EditorCamera = editorCamera && context.GetCameraPose;
        if (context.GetCameraPose)
            view.Pose = context.GetCameraPose();
        if (const Ref<Scene> scene = context.GetActiveScene ? context.GetActiveScene() : nullptr)
        {
            view.HasScene = true;
            view.SceneDrawn = WeakRef<Scene>(scene);
        }
        return view;
    }

    // Main thread only. Whether the frame shows what was asked for: the same live
    // scene through the same camera. In Play the game owns its camera, and a call that
    // placed none asked for whatever the game shows, so only the scene counts there.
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
        // A camera nobody moved rebuilds the same pose bit for bit, so the tolerance does
        // not grow with the value: far from the origin, or many turns round, that hid a move.
        const auto same = [](f32 a, f32 b)
        { return std::abs(a - b) <= 1e-6f; };
        const McpCameraPose& a = rendered.Pose;
        const McpCameraPose& b = requested.Pose;
        return same(a.Position.x, b.Position.x) && same(a.Position.y, b.Position.y) && same(a.Position.z, b.Position.z) &&
               same(a.YawRadians, b.YawRadians) && same(a.PitchRadians, b.PitchRadians) && same(a.FovDegrees, b.FovDegrees);
    }

    // Main thread only. `now` was just rendered after `last`: counts the frames in a
    // row that drew one view at one size, which is how long its temporal history has
    // settled. The size is not part of Shows(): no call asks for one, and an override set
    // just before a capture reaches the viewport a frame later.
    inline void NoteRenderedView(McpRenderedView& last, McpRenderedView now)
    {
        const bool resized = now.Pose.ViewportWidth != last.Pose.ViewportWidth || now.Pose.ViewportHeight != last.Pose.ViewportHeight;
        now.Frames = !resized && Shows(now, last) ? last.Frames + 1 : 1;
        now.Rendered = last.Rendered + 1;
        last = std::move(now);
    }

    // The frames that settled `requested` since the call asked for it: placing a camera
    // cuts the temporal history, also when it already stood there.
    [[nodiscard]] inline u64 SettledFrames(const McpRenderedView& rendered, const McpRenderedView& requested)
    {
        return std::min(rendered.Frames, rendered.Rendered - std::min(rendered.Rendered, requested.Rendered));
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
            snapshot.m_Borrows = context.ViewBorrows;
            snapshot.m_Borrow = std::make_shared<McpViewBorrow>();
            context.ViewBorrows->Active.push_back(snapshot.m_Borrow);
            if (context.GetCameraPose && context.RestoreCameraPose)
            {
                snapshot.m_Borrow->Camera = context.GetCameraPose();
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
                snapshot.m_Borrow->Viewport = context.GetViewportSizeOverride ? context.GetViewportSizeOverride() : glm::uvec2(0u, 0u);
            }
            return snapshot;
        }

        // Once per snapshot; a second call, and a default-constructed snapshot, do
        // nothing: nothing is borrowed any more, or ever was.
        void Restore() const
        {
            if (m_ContextAlive.expired())
                return;
            if (const auto pose = Detail::EndBorrow(*m_Borrows, *m_Borrow, &McpViewBorrow::Camera))
                m_RestoreCameraPose(*pose);
            if (const auto size = Detail::EndBorrow(*m_Borrows, *m_Borrow, &McpViewBorrow::Viewport))
                m_SetViewportSizeOverride(size->x, size->y);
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
        std::shared_ptr<McpViewBorrows> m_Borrows;
        std::shared_ptr<McpViewBorrow> m_Borrow;
        std::function<void(const McpCameraPose&)> m_RestoreCameraPose;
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
