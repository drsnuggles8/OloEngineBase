#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scene/Scene.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine
{
    class SaveGamePanel
    {
      public:
        SaveGamePanel() = default;

        void SetContext(const Ref<Scene>& scene, std::function<Ref<Framebuffer>()> viewportTarget)
        {
            m_Scene = scene;
            m_ViewportTarget = std::move(viewportTarget);
        }

        void OnImGuiRender(bool* p_open = nullptr);

        // Trigger save/load from outside (e.g., keyboard shortcuts)
        void TriggerQuickSave();
        void TriggerQuickLoad();

      private:
        void DrawSaveSection();
        [[nodiscard]] std::vector<u8> CaptureThumbnail() const;
        void DrawLoadSection();
        static void DrawSettingsSection();
        void RefreshSaveList();
        void FormatTimestamp(i64 timestamp, char* buffer, sizet bufferSize) const;

        Ref<Scene> m_Scene;
        std::function<Ref<Framebuffer>()> m_ViewportTarget;

        // Save list cache
        std::vector<SaveFileInfo> m_SaveFiles;
        bool m_NeedsRefresh = true;

        // New save state
        char m_NewSaveName[128] = "MySave";
        static constexpr sizet kMaxSaveNameLength = sizeof(m_NewSaveName);
        bool m_IncludeThumbnail = true;

        // Delete confirmation
        std::string m_PendingDeleteSlot;

        // Auto-save settings
        f32 m_AutoSaveInterval = 0.0f;

        // Status message
        std::string m_StatusMessage;
        f32 m_StatusTimer = 0.0f;
    };

} // namespace OloEngine
