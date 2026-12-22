#include "OloEnginePCH.h"
#include "OloEngine/UI/UIShapes.h"

#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/UI/UIIconAtlas.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace OloEngine
{
    namespace
    {
        f32 Metric(f32 value)
        {
            return std::isfinite(value) ? std::clamp(value, 0.0f, 4096.0f) : 0.0f;
        }

        glm::vec2 Finite(glm::vec2 value)
        {
            return { std::isfinite(value.x) ? value.x : 0.0f, std::isfinite(value.y) ? value.y : 0.0f };
        }

        UIShape ResolveShape(const auto& widget, glm::vec4 fill, f32 scale, bool dashed)
        {
            return {
                .Fill = fill,
                .End = widget.m_Gradient ? widget.m_GradientEnd : fill,
                .Radii = widget.m_CornerRadii * scale,
                .Border = widget.m_BorderColor,
                .Shadow = widget.m_ShadowColor,
                .Offset = Finite(widget.m_ShadowOffset) * scale,
                .Width = Metric(widget.m_BorderWidth) * scale,
                .Blur = Metric(widget.m_ShadowBlur) * scale,
                .Dash = dashed ? 4.0f * scale : 0.0f,
                .Pill = widget.m_Pill,
                .Outline = widget.m_Outline,
                .Size = Metric(widget.m_OutlineSize) * scale,
                .Angles = Finite(widget.m_OutlineAngles),
                .Line = widget.m_LineColor,
                .LineWidth = Metric(widget.m_LineWidth) * scale,
                .LineInset = Metric(widget.m_LineInset) * scale,
                .Sheen = std::min(Metric(widget.m_Sheen), 1.0f),
                .Depth = Metric(widget.m_Depth) * scale,
                .Hatch = std::isfinite(widget.m_Hatch) ? std::clamp(widget.m_Hatch, -4096.0f, 4096.0f) * scale : 0.0f,
                .Radial = widget.m_Radial
            };
        }

        // An outline's size as the shader can cut it: a point is no deeper than the plate is
        // wide, a ridge no higher than half the plate, and edge waves have a length.
        f32 OutlineSize(const UIShape& shape, glm::vec2 extent)
        {
            const f32 size = Metric(shape.Size);
            const f32 shortEdge = std::min(extent.x, extent.y);
            using enum UIOutline;
            switch (shape.Outline)
            {
                case ArrowRight:
                case ArrowLeft:
                case Pennant:
                    return std::min(size, 0.75f * extent.x);
                case Arched:
                case Gabled:
                    return std::min(size, 0.5f * extent.y);
                case Arc:
                case Needle:
                case Line:
                    // 0.5 px still draws; a ring is at most a full disc.
                    return std::clamp(size, 0.5f, std::max(0.5f, shape.Outline == Arc ? 0.5f * shortEdge : shortEdge));
                case Scalloped:
                case Perforated:
                case Torn:
                    return std::max(size, 1.0f);
                case Tag:
                    // The hole keeps a rim above and below it.
                    return std::min(size, 0.7f * extent.y);
                default:
                    return size;
            }
        }

        // A bar of counted icons, each as tall as the bar and centred on its segment: a narrow icon
        // may stand closer than it is wide. The filled share takes the fill colour, the rest the
        // background's.
        void DrawFigures(glm::vec2 position, glm::vec2 size, const UIProgressBarComponent& bar, const UIShapes::Bar& layout, int axis, UIShape shape, int entityID)
        {
            const int across = 1 - axis;
            const f32 side = std::abs(size[across]);
            for (i32 i = 0; i < layout.Segments; ++i)
            {
                const f32 from = layout.Direction * static_cast<f32>(i) * layout.Step;
                auto start = position;
                start[axis] += from + 0.5f * layout.Direction * (layout.Length - side);
                glm::vec2 cell = size;
                cell[axis] = layout.Direction * side;
                const f32 filled = std::clamp(layout.Fraction * static_cast<f32>(layout.Segments) - static_cast<f32>(i), 0.0f, 1.0f);
                if (filled < 1.0f)
                {
                    shape.Fill = bar.m_BackgroundColor;
                    shape.IconSpan = UIShapes::IconSpanAlong(axis, filled, 1.0f);
                    Renderer2D::DrawUIShape(start, cell, shape, entityID);
                }
                if (filled > 0.0f)
                {
                    shape.Fill = bar.m_FillColor;
                    shape.IconSpan = UIShapes::IconSpanAlong(axis, 0.0f, filled);
                    Renderer2D::DrawUIShape(start, cell, shape, entityID);
                }
            }
        }
    } // namespace

    glm::vec4 UIShapes::IconSpanAlong(int axis, f32 from, f32 to)
    {
        return axis == 0 ? glm::vec4(from, to, 0.0f, 1.0f) : glm::vec4(0.0f, 1.0f, from, to);
    }

    UIShape UIShapes::Resolve(const UIPanelComponent& panel, f32 scale)
    {
        auto shape = ResolveShape(panel, panel.m_BackgroundColor, scale, panel.m_DashedBorder);
        shape.Tile = Metric(panel.m_TextureTile) * scale;
        if (shape.Tile > 0.0f)
            shape.Material = panel.m_BackgroundTexture;
        return shape;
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

    void UIShapeBatch::Clear()
    {
        m_Vertices.Empty();
        m_Material.Reset();
    }

    void UIShapeBatch::Reset()
    {
        m_Vertices.Reset();
        m_Material.Reset();
    }

    bool UIShapeBatch::Takes(const UIShape& shape) const
    {
        return !Full() && (!shape.Material || !m_Material || shape.Material == m_Material);
    }

    void UIShapeBatch::Append(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID)
    {
        if (!Takes(shape) || !std::isfinite(size.x) || !std::isfinite(size.y))
            return;

        const glm::vec2 extent = glm::abs(size);
        if (!(extent.x > 0.0f && extent.y > 0.0f))
            return;

        const glm::vec2 sign{ size.x < 0.0f ? -1.0f : 1.0f, size.y < 0.0f ? -1.0f : 1.0f };
        const f32 limit = 0.5f * std::min(extent.x, extent.y);
        glm::vec4 radii = shape.Radii;
        for (int i = 0; i < 4; ++i)
            radii[i] = shape.Pill ? limit : std::min(Metric(radii[i]), limit);
        if (shape.Icon >= 0)
            radii = shape.IconSpan;
        if (shape.Material)
            m_Material = shape.Material;
        const f32 outlineSize = OutlineSize(shape, extent);

        // Only the shadow and the plate's thickness expand the footprint. Negative sizes keep positive
        // screen-space quad winding while mirroring local coordinates around
        // the centre so radii, gradient, shadow offset and icons mirror too.
        const bool shadow = shape.Shadow.a > 0.0f;
        const auto padding = glm::vec2(1.0f);
        const auto half = extent * 0.5f;
        const auto center = position + size * 0.5f;
        const auto screenOffset = shape.Offset * sign;
        const glm::vec2 depth{ 0.0f, shape.Depth * sign.y };
        const auto lo = -half - padding + glm::min(depth, shadow ? glm::min(screenOffset - shape.Blur, glm::vec2(0)) : glm::vec2(0));
        const auto hi = half + padding + glm::max(depth, shadow ? glm::max(screenOffset + shape.Blur, glm::vec2(0)) : glm::vec2(0));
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
                { static_cast<f32>(std::to_underlying(shape.Outline)), outlineSize, shape.Angles },
                { shape.Material ? shape.Tile : 0.0f, shape.Hatch, shape.Sheen, shape.Radial ? 1.0f : 0.0f },
                { shape.LineInset, shape.LineWidth, shape.Depth, shape.Material && shape.Material->GetSpecification().SRGB ? 1.0f : 0.0f },
                shape.Line,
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
        if (shape.Icon = UIIconAtlas::Find(bar.m_SegmentIcon); shape.Icon >= 0)
        {
            DrawFigures(position, size, bar, layout, axis, shape, entityID);
            return;
        }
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
