#include "OloEnginePCH.h"
#include "OloEngine/UI/UIShapes.h"

#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        f32 Metric(f32 value)
        {
            return std::isfinite(value) ? std::clamp(value, 0.0f, 4096.0f) : 0.0f;
        }

        UIShape ResolveShape(const auto& widget, glm::vec4 fill, f32 scale, bool dashed)
        {
            const auto offset = widget.m_ShadowOffset;
            return {
                .Fill = fill,
                .End = widget.m_Gradient ? widget.m_GradientEnd : fill,
                .Radii = widget.m_CornerRadii * scale,
                .Border = widget.m_BorderColor,
                .Shadow = widget.m_ShadowColor,
                .Offset = glm::vec2{ std::isfinite(offset.x) ? offset.x : 0, std::isfinite(offset.y) ? offset.y : 0 } * scale,
                .Width = Metric(widget.m_BorderWidth) * scale,
                .Blur = Metric(widget.m_ShadowBlur) * scale,
                .Dash = dashed ? 4.0f * scale : 0.0f,
                .Pill = widget.m_Pill
            };
        }
    } // namespace

    UIShape UIShapes::Resolve(const UIPanelComponent& panel, f32 scale)
    {
        return ResolveShape(panel, panel.m_BackgroundColor, scale, panel.m_DashedBorder);
    }

    UIShape UIShapes::Resolve(const UIButtonComponent& button, f32 scale)
    {
        const auto state = button.m_Interactable ? button.m_State : UIButtonState::Disabled;
        auto fill = button.m_Selected ? button.m_SelectedColor : button.m_NormalColor;
        switch (state)
        {
            case UIButtonState::Hovered:
                fill = button.m_HoveredColor;
                break;
            case UIButtonState::Pressed:
                fill = button.m_PressedColor;
                break;
            case UIButtonState::Disabled:
                fill = button.m_DisabledColor;
                break;
            default:
                break;
        }
        return ResolveShape(button, fill, scale, button.m_DashedBorder || (state == UIButtonState::Disabled && button.m_DisabledDashed));
    }

    void UIShapeBatch::Append(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID)
    {
        if (Full() || !std::isfinite(size.x) || !std::isfinite(size.y))
            return;

        const glm::vec2 extent = glm::abs(size);
        if (!(extent.x > 0.0f && extent.y > 0.0f))
            return;

        const glm::vec2 sign{ size.x < 0.0f ? -1.0f : 1.0f, size.y < 0.0f ? -1.0f : 1.0f };
        const f32 limit = 0.5f * std::min(extent.x, extent.y);
        glm::vec4 radii = shape.Radii;
        for (int i = 0; i < 4; ++i)
            radii[i] = shape.Pill ? limit : std::min(Metric(radii[i]), limit);

        // Only the shadow expands the footprint. Negative sizes keep positive
        // screen-space quad winding while mirroring local coordinates around
        // the centre so radii, gradient, shadow offset and icons mirror too.
        const bool shadow = shape.Shadow.a > 0.0f;
        const auto padding = glm::vec2(1.0f);
        const auto half = extent * 0.5f;
        const auto center = position + size * 0.5f;
        const auto screenOffset = shape.Offset * sign;
        const auto lo = -half - padding + (shadow ? glm::min(screenOffset - shape.Blur, glm::vec2(0)) : glm::vec2(0));
        const auto hi = half + padding + (shadow ? glm::max(screenOffset + shape.Blur, glm::vec2(0)) : glm::vec2(0));
        for (const auto screenLocal : { lo, glm::vec2(hi.x, lo.y), hi, glm::vec2(lo.x, hi.y) })
        {
            m_Vertices.Add(UIShapeVertex{
                { center + screenLocal, screenLocal * sign },
                { half, std::min(shape.Width, limit), shape.Dash },
                radii,
                shape.Fill,
                shape.End,
                shape.Border,
                shape.Shadow,
                { shape.Offset, shape.Blur, static_cast<f32>(shape.Icon) },
                entityID });
        }
    }

    f32 UIShapes::Bar::FillLength(i32 index) const
    {
        return Length * std::clamp(Fraction * static_cast<f32>(Segments) - static_cast<f32>(index), 0.0f, 1.0f);
    }

    UIShapes::Bar UIShapes::LayoutBar(const UIProgressBarComponent& bar, f32 signedLength, f32 scale)
    {
        // A mirrored bar lays out on its magnitude; a signed length would turn
        // the gap clamp, the segment extent and every fill length negative.
        const f32 direction = signedLength < 0.0f ? -1.0f : 1.0f;
        const f32 length = std::abs(signedLength);
        const i32 count = std::clamp(bar.m_Segments, 1, 256);
        const auto n = static_cast<f32>(count);
        const f32 gap = count > 1 ? std::min(Metric(bar.m_SegmentGap) * scale, length / n) : 0.0f;
        const f32 extent = (length - (n - 1) * gap) / n;
        const f32 range = bar.m_MaxValue - bar.m_MinValue;
        const f32 fraction = range > 0 ? (bar.m_Value - bar.m_MinValue) / range : 0;
        return { count, extent + gap, extent, std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f, direction };
    }

    void UIShapes::DrawBar(glm::vec2 position, glm::vec2 size, const UIProgressBarComponent& bar, int entityID, f32 scale)
    {
        const int axis = bar.m_FillMethod == UIFillMethod::Vertical ? 1 : 0;
        const auto layout = LayoutBar(bar, size[axis], scale);
        UIShape shape;
        shape.Radii = glm::vec4(Metric(bar.m_CornerRadius) * scale);
        for (i32 i = 0; i < layout.Segments; ++i)
        {
            auto start = position;
            start[axis] += layout.Direction * static_cast<f32>(i) * layout.Step;
            size[axis] = layout.Direction * layout.Length;
            shape.Fill = shape.End = bar.m_BackgroundColor;
            Renderer2D::DrawUIShape(start, size, shape, entityID);
            const f32 fill = layout.FillLength(i);
            size[axis] = layout.Direction * fill;
            if (fill > 0)
            {
                shape.Fill = shape.End = bar.m_FillColor;
                Renderer2D::DrawUIShape(start, size, shape, entityID);
            }
        }
    }
} // namespace OloEngine
