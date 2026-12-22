#pragma once

// =============================================================================
// McpEditorViewSnapshot -- the camera pose and the viewport size override an
// automation command borrows from the user's editor, and the way back.
//
// Restore() works after the request is over: a cancelled call may not marshal any
// more, so its cleanup runs from the game-thread queue, where the host may be gone.
// The snapshot therefore keeps copies of the context's functions and calls none of
// them once the context has expired.
// =============================================================================

#include "MCP/McpServer.h"

#include <functional>
#include <memory>
#include <optional>

namespace OloEngine::MCP
{
    // Main thread only.
    class McpEditorViewSnapshot
    {
      public:
        [[nodiscard]] static McpEditorViewSnapshot Take(const EditorMcpContext& context)
        {
            McpEditorViewSnapshot snapshot;
            snapshot.m_ContextAlive = context.Alive;
            snapshot.m_GetActiveScene = context.GetActiveScene;
            if (context.GetCameraPose && context.RestoreCameraPose)
            {
                snapshot.m_Pose = context.GetCameraPose();
                snapshot.m_RestoreCameraPose = context.RestoreCameraPose;
            }
            if (context.SetViewportSizeOverride)
            {
                snapshot.m_SetViewportSizeOverride = context.SetViewportSizeOverride;
                if (context.GetViewportSizeOverride)
                    snapshot.m_ViewportOverride = context.GetViewportSizeOverride();
            }
            return snapshot;
        }

        void Restore() const
        {
            if (m_ContextAlive.expired())
                return;
            if (m_Pose)
                m_RestoreCameraPose(*m_Pose);
            // 0x0 clears the override: there was none.
            if (m_SetViewportSizeOverride)
                m_SetViewportSizeOverride(m_ViewportOverride.x, m_ViewportOverride.y);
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
        std::optional<McpCameraPose> m_Pose;
        std::function<void(const McpCameraPose&)> m_RestoreCameraPose;
        glm::uvec2 m_ViewportOverride{ 0u, 0u };
        std::function<void(u32, u32)> m_SetViewportSizeOverride;
    };
} // namespace OloEngine::MCP
