#include "OloEnginePCH.h"
#include "OloEngine/UI/UIDataLayer.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UINavigationSystem.h"
#include "OloEngine/UI/UIRenderer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace OloEngine
{
    namespace
    {
        void StyleText(UITextComponent& label, const UIStyle& style)
        {
            label.m_Alignment = UITextAlignment::MiddleLeft;
            label.m_Color = style.Foreground;
            label.m_FontSize = style.FontSize;
            if (style.Font != 0 && Project::HasAssetManager() && AssetManager::IsAssetHandleValid(style.Font) &&
                AssetManager::GetAssetType(style.Font) == AssetType::Font)
                label.m_FontAsset = AssetManager::GetAsset<Font>(style.Font);
        }

        void DrawHistory(const UIDataState& state, const UIResolvedRectComponent& rect, const UIStyle& style, int eid)
        {
            const f32 stroke = 2 * rect.m_Scale;
            const auto inner = rect.m_Size - glm::vec2(stroke * 2);
            if (inner.x <= 0 || inner.y <= 0)
                return;
            for (const auto& segment : state.Chart)
            {
                const glm::vec2 a = rect.m_Position + stroke + segment.From * inner;
                const glm::vec2 b = rect.m_Position + stroke + segment.To * inner;
                if (state.Binding.m_ChartType == 2)
                {
                    if (b.y > a.y)
                        UIRenderer::DrawRect(a, b - a, style.Accent, eid);
                }
                else
                {
                    const auto delta = b - a;
                    const auto length = glm::length(delta);
                    const auto angle = length > 0 ? glm::degrees(std::atan2(delta.y, delta.x)) : 0.0f;
                    Renderer2D::DrawRotatedQuad((a + b) * 0.5f, { length + stroke, stroke }, angle, style.Accent);
                }
            }
        }

        void DrawTable(const UIDataState& state, const UIResolvedRectComponent& rect, const UIStyle& style, int eid)
        {
            const auto n = state.Columns.Num();
            const auto scale = rect.m_Scale;
            const auto width = rect.m_Size.x - 8 * scale;
            const f32 header = state.Header() * scale;
            const f32 height = state.Window.RowHeight * scale;
            if (n == 0 || width <= 0 || rect.m_Size.y <= header)
                return;
            const auto column = width / static_cast<f32>(n);
            UITextComponent label;
            StyleText(label, style);
            auto cell = [&](i32 col, f32 y, f32 h)
            {
                const glm::vec2 position = rect.m_Position + glm::vec2(static_cast<f32>(col) * column + 4 * scale, y);
                if (column > 8 * scale)
                    UIRenderer::DrawUIText(position, { column - 8 * scale, h }, label, eid, scale, true);
            };
            if (header > 0)
            {
                UIRenderer::DrawRect(rect.m_Position, { width, header }, style.Accent, eid);
                for (i32 col = 0; col < n; ++col)
                {
                    label.m_Text = state.Columns[col].ToStdString();
                    if (state.Binding.m_SortColumn == col)
                        label.m_Text += state.Binding.m_Descending ? " -" : " +";
                    cell(col, 0, header);
                }
            }
            if (!state.Window.Count)
                return;
            // One clip change per body, independent of the number of cells.
            UIRenderer::PushClipRect(rect.m_Position + glm::vec2(0, header), { width, rect.m_Size.y - header });
            const auto count = static_cast<i32>(state.Window.Count);
            for (i32 slot = 0; slot < count; ++slot)
            {
                const f32 y = header + static_cast<f32>(slot) * height - state.Window.Offset * scale;
                const auto key = state.Rows[slot].Key;
                if (state.Selected == key || state.Hovered == key)
                {
                    auto color = style.Accent;
                    if (state.Selected != key)
                        color.a *= 0.4f;
                    UIRenderer::DrawRect(rect.m_Position + glm::vec2(0, y), { width, height }, color, eid);
                }
                for (i32 col = 0; col < n; ++col)
                {
                    label.m_Text = state.Cells[slot * n + col].ToStdString();
                    cell(col, y, height);
                }
            }
            UIRenderer::PopClipRect();
        }
    } // namespace

    void UIDataLayer::Draw(entt::entity id, const UIResolvedRectComponent& rect) const
    {
        const auto* state = Find(id);
        if (!state)
            return;
        const auto style = state->Style.value_or(UIStyle{});
        const int eid = static_cast<int>(std::to_underlying(id));
        if (state->ScrollView)
            DrawTable(*state, rect, style, eid);
        else if (!state->Chart.IsEmpty())
            DrawHistory(*state, rect, style, eid);
    }

    UITextComponent& UITooltip::Resolve(const std::string& pattern, std::optional<u64> key)
    {
        const auto locale = LocalizationManager::GetGeneration();
        if (m_Pattern.ToView() != pattern || m_Key != key || m_Locale != locale)
        {
            m_Pattern = FString(pattern);
            m_Key = key;
            m_Locale = locale;
            const TextFormatter::ParamMap params{ { "key", key ? std::to_string(*key) : "" } };
            m_Label.m_Text = pattern.starts_with('@') ? LocalizationManager::Format(pattern.substr(1), params)
                                                      : TextFormatter::Format(pattern, params);
        }
        return m_Label;
    }

    void UIDataLayer::DrawTooltip(Scene& scene, glm::vec2 viewport)
    {
        // Hover wins over keyboard focus. A table tip follows the record,
        // never the slot that happened to show it on the previous frame.
        for (const bool pointer : { true, false })
        {
            for (auto&& [id, data, rect] : scene.GetAllEntitiesWith<UIDataComponent, UIResolvedRectComponent>().each())
            {
                const auto* state = Find(id);
                if (!state || data.m_Tooltip.empty() || state->Dismissed || !state->Visible())
                    continue;
                Entity widget{ id, &scene };
                if (pointer ? !state->PointerOver : static_cast<u64>(scene.GetUINavigation().GetFocus()) != static_cast<u64>(widget.GetUUID()))
                    continue;
                const auto key = pointer ? state->Hovered : state->Selected;
                if (state->ScrollView && !key)
                    continue;
                const auto style = state->Style.value_or(UIStyle{});
                const f32 scale = rect.m_Scale;
                const auto size = glm::min(viewport, glm::vec2(280, style.FontSize + 16) * scale);
                const auto anchor = pointer ? m_Mouse : rect.m_Position + rect.m_Size;
                const auto position = glm::clamp(anchor + 12 * scale, glm::vec2(0), viewport - size);
                const int eid = static_cast<int>(std::to_underlying(id));
                if (!m_Tooltip)
                    m_Tooltip.emplace();
                auto& label = m_Tooltip->Resolve(data.m_Tooltip, key);
                // A theme reload or a different widget can change the font even
                // when the formatted tooltip text stays identical.
                label.m_FontAsset = Font::GetDefault();
                StyleText(label, style);
                UIRenderer::PushClipRect(position, size);
                UIRenderer::DrawRect(position, size, style.Background, eid);
                UIRenderer::DrawRect(position, { 3 * scale, size.y }, style.Accent, eid);
                UIRenderer::DrawUIText(position + glm::vec2(8 * scale, 0), { size.x - 16 * scale, size.y }, label, eid, scale, true);
                UIRenderer::PopClipRect();
                return;
            }
        }
    }
} // namespace OloEngine
