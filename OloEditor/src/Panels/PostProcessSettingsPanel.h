#pragma once

#include "OloEngine/Renderer/PostProcessSettings.h"
#include "../UndoRedo/SpecializedCommands.h"

namespace OloEngine
{
    class CommandHistory;

    class PostProcessSettingsPanel
    {
      public:
        PostProcessSettingsPanel() = default;
        ~PostProcessSettingsPanel() = default;

        void OnImGuiRender(bool* p_open = nullptr);

        void SetCommandHistory(CommandHistory* history)
        {
            m_CommandHistory = history;
        }

      private:
        CommandHistory* m_CommandHistory = nullptr;
        bool m_IsEditing = false;
        std::optional<PostProcessFullSnapshot> m_Snapshot;
        void DrawToneMappingSection() const;
        void DrawBloomSection() const;
        void DrawVignetteSection() const;
        // Player accessibility preferences (issue #458). Process-global, NOT
        // part of PostProcessSettings and therefore deliberately outside this
        // panel's scene-undo snapshot — see AccessibilitySettings.h.
        static void DrawAccessibilitySection();
        // HDR display output preferences and the backend's diagnosed mode (#1353).
        static void DrawDisplayOutputSection();
        void DrawChromaticAberrationSection() const;
        void DrawColorGradingSection() const;
        void DrawFXAASection() const;
        void DrawCloudSection() const;
        void DrawTAASection() const;
        void DrawCASSection() const;
        void DrawUpscaleSection() const;
        void DrawDOFSection() const;
        void DrawMotionBlurSection() const;
        void DrawAOSection() const;
        void DrawSSRSection() const;
        void DrawSSGISection() const;
        void DrawContactShadowSection() const;
        void DrawSkinDiffusionSection() const;
        void DrawSnowSection() const;
        void DrawWindSection() const;
        void DrawSnowAccumulationSection() const;
        void DrawSnowEjectaSection() const;
        void DrawPrecipitationSection() const;
        void DrawFogSection() const;
        static void DrawAtmosphericScatteringSection(FogSettings& fog);
        static void DrawVolumetricFogSection(FogSettings& fog);
    };
} // namespace OloEngine
