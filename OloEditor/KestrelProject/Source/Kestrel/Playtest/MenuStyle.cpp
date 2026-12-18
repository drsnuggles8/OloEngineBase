#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuStyle.h"

#include <algorithm>
#include <imgui.h>

namespace Kestrel::Menu
{
    namespace
    {
        // KestrelStyle.cs, in the same order.
        constexpr ImVec4 kSurface{ 0.045f, 0.06f, 0.075f, 0.94f };
        constexpr ImVec4 kSurfaceRaised{ 0.09f, 0.115f, 0.135f, 0.9f };
        constexpr ImVec4 kHover{ 0.16f, 0.21f, 0.24f, 0.95f };
        constexpr ImVec4 kPressed{ 0.26f, 0.33f, 0.37f, 0.98f };
        constexpr ImVec4 kDisabled{ 0.06f, 0.07f, 0.08f, 0.55f };
        constexpr ImVec4 kText{ 0.93f, 0.95f, 0.96f, 1.0f };
        constexpr ImVec4 kTextMuted{ 0.66f, 0.72f, 0.76f, 1.0f };
        constexpr ImVec4 kAccent{ 0.86f, 0.9f, 0.93f, 1.0f };
        // KestrelStyle.Tone(Caution), for the warning line's text.
        constexpr ImVec4 kCaution{ 0.92f, 0.78f, 0.42f, 1.0f };

        constexpr int kColours = 25;
        constexpr int kVars = 8;
    } // namespace

    f32 TextSize(const f32 height)
    {
        return std::max(14.0f, 18.0f * height / 1080.0f);
    }

    ScopedStyle::ScopedStyle(const f32 viewportHeight)
    {
        const f32 size = TextSize(viewportHeight);
        m_Scale = size / 18.0f;
        ImGui::PushFont(nullptr, size);

        ImGui::PushStyleColor(ImGuiCol_WindowBg, kSurface);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{ 0, 0, 0, 0 });
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kSurface);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4{ kAccent.x, kAccent.y, kAccent.z, 0.18f });
        ImGui::PushStyleColor(ImGuiCol_Text, kText);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, kTextMuted);
        ImGui::PushStyleColor(ImGuiCol_Button, kSurfaceRaised);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, kPressed);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, kSurfaceRaised);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kPressed);
        ImGui::PushStyleColor(ImGuiCol_Header, kSurfaceRaised);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, kHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, kPressed);
        ImGui::PushStyleColor(ImGuiCol_CheckMark, kAccent);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, kAccent);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, kText);
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4{ kAccent.x, kAccent.y, kAccent.z, 0.25f });
        ImGui::PushStyleColor(ImGuiCol_Tab, kSurfaceRaised);
        ImGui::PushStyleColor(ImGuiCol_TabHovered, kHover);
        ImGui::PushStyleColor(ImGuiCol_TabSelected, kPressed);
        ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, kAccent);
        ImGui::PushStyleColor(ImGuiCol_TabDimmed, kSurfaceRaised);
        ImGui::PushStyleColor(ImGuiCol_TabDimmedSelected, kPressed);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 28.0f * m_Scale, 24.0f * m_Scale });
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 12.0f * m_Scale, 10.0f * m_Scale });
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 12.0f * m_Scale, 7.0f * m_Scale });
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f * m_Scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * m_Scale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, { 0.0f, 0.5f });
        // ImGui dims a disabled item by an alpha, not a colour: KestrelStyle.Disabled's.
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, kDisabled.w);
        static_assert(kColours == 25 && kVars == 8);
    }

    ScopedStyle::~ScopedStyle()
    {
        ImGui::PopStyleVar(kVars);
        ImGui::PopStyleColor(kColours);
        ImGui::PopFont();
    }

    void Heading(const char* text, const f32 factor)
    {
        ImGui::PushFont(nullptr, ImGui::GetFontSize() * factor);
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
    }

    void Note(const char* text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    }

    void Warning(const char* text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kCaution);
        ImGui::TextWrapped("Note: %s", text);
        ImGui::PopStyleColor();
    }
} // namespace Kestrel::Menu
