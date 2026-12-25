#include "OloEnginePCH.h"
#include "UIRenderer.h"
#include "OloEngine/UI/UIShapes.h"
#include "OloEngine/UI/UIIconAtlas.h"
#include "UITextLayout.h"

// Raw GL below is part of the issue #691 step-2 sweep backlog; the
// include is direct rather than transitive through RendererAPI.h, which is
// now GL-free.
#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/SlugData.h"
#include "OloEngine/Scene/Components.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <stack>
#include <utility>

namespace OloEngine
{
    static glm::mat4 MakeTransform(const glm::vec2& position, const glm::vec2& size)
    {
        const glm::vec3 center{ position.x + size.x * 0.5f, position.y + size.y * 0.5f, 0.0f };
        return glm::translate(glm::mat4(1.0f), center) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });
    }

    // The UI's y points down, and a texture's v points up: a file is loaded with its bottom row first.
    // These are the coordinates at a rect's top left and bottom right that show a picture upright.
    static constexpr glm::vec2 kPictureTop{ 0.0f, 1.0f };
    static constexpr glm::vec2 kPictureBottom{ 1.0f, 0.0f };

    // The UI is drawn after the tone map, in display-encoded colours, but an sRGB texture is sampled as
    // linear light. The quad shader encodes such a sample again, so that it has the file's colour.
    static bool EncodesForDisplay(const Ref<Texture2D>& texture)
    {
        return texture->GetSpecification().SRGB;
    }

    // Clip rect stack for scissor testing
    struct ClipRect
    {
        // Engine types, not GL ones: these are scissor-rect COORDINATES, not GL
        // objects, and RenderCommand::SetScissorBox already takes i32/u32.
        // Spelling them GLint/GLsizei was the only reason this translation unit
        // needed <glad/gl.h> while making zero GL calls (issue #691).
        i32 x, y;
        u32 width, height;
    };
    static std::stack<ClipRect> s_ClipStack;
    static f32 s_ViewportHeight = 0.0f;
    static glm::mat4 s_CurrentProjection{ 1.0f };

    void UIRenderer::BeginScene(const glm::mat4& projection)
    {
        OLO_PROFILE_FUNCTION();
        s_CurrentProjection = projection;
        // Extract viewport height from the ortho projection for scissor Y-flip
        // ortho(0, w, h, 0, -1, 1) => projection[1][1] = -2/h => h = -2/projection[1][1]
        // Tolerance check guards against division-by-near-zero; an actual zero or
        // any subnormal value here would be a degenerate projection. Reset to
        // 0.0f on the degenerate path so a stale viewport height from a prior
        // BeginScene can't leak into PushClipRect's Y-flip math.
        if (constexpr f32 projectionEpsilon = 1e-6f; std::abs(projection[1][1]) > projectionEpsilon)
        {
            s_ViewportHeight = glm::abs(-2.0f / projection[1][1]);
        }
        else
        {
            s_ViewportHeight = 0.0f;
        }
        Renderer2D::BeginScene(OloEngine::Camera(projection), glm::mat4(1.0f));
    }

    void UIRenderer::EndScene()
    {
        OLO_PROFILE_FUNCTION();
        // Clear clip stack if any remain
        while (!s_ClipStack.empty())
        {
            s_ClipStack.pop();
        }
        Renderer2D::EndScene();
        RenderCommand::DisableScissorTest();
    }

    void UIRenderer::PushClipRect(const glm::vec2& position, const glm::vec2& size)
    {
        OLO_PROFILE_FUNCTION();
        // Flush current batch before changing scissor state
        Renderer2D::EndScene();

        // Scissor origin is per-backend (ADR 0011 amendment (85)): glScissor
        // is bottom-left/Y-up, so GL converts from UI space (Y-down);
        // VkRect2D is top-left/Y-down — the same space UI coordinates and the
        // top-down Vulkan render target already live in — so the old
        // unconditional conversion clipped the vertically mirrored band there.
        const bool glScissorSpace = RendererAPI::GetAPI() == RendererAPI::API::OpenGL;
        i32 x = static_cast<i32>(position.x);
        i32 y = glScissorSpace ? static_cast<i32>(s_ViewportHeight - position.y - size.y)
                               : static_cast<i32>(position.y);
        u32 w = static_cast<u32>(size.x);
        u32 h = static_cast<u32>(size.y);

        // Intersect with parent clip rect if any
        if (!s_ClipStack.empty())
        {
            const auto& parent = s_ClipStack.top();
            i32 x2 = glm::max(x, parent.x);
            i32 y2 = glm::max(y, parent.y);
            i32 right = glm::min(x + static_cast<i32>(w), parent.x + static_cast<i32>(parent.width));
            i32 top = glm::min(y + static_cast<i32>(h), parent.y + static_cast<i32>(parent.height));
            x = x2;
            y = y2;
            w = static_cast<u32>(glm::max(right - x2, 0));
            h = static_cast<u32>(glm::max(top - y2, 0));
        }

        s_ClipStack.push({ x, y, w, h });
        RenderCommand::EnableScissorTest();
        RenderCommand::SetScissorBox(x, y, w, h);

        // Restart batch with same projection
        Renderer2D::BeginScene(OloEngine::Camera(s_CurrentProjection), glm::mat4(1.0f));
    }

    void UIRenderer::PopClipRect()
    {
        OLO_PROFILE_FUNCTION();
        // Flush current batch
        Renderer2D::EndScene();

        if (!s_ClipStack.empty())
        {
            s_ClipStack.pop();
        }

        if (s_ClipStack.empty())
        {
            RenderCommand::DisableScissorTest();
        }
        else
        {
            const auto& parent = s_ClipStack.top();
            RenderCommand::SetScissorBox(parent.x, parent.y, parent.width, parent.height);
        }

        // Restart batch with same projection
        Renderer2D::BeginScene(OloEngine::Camera(s_CurrentProjection), glm::mat4(1.0f));
    }

    void UIRenderer::DrawRect(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color, int entityID)
    {
        Renderer2D::OrderQuadAfterPendingText();
        Renderer2D::DrawQuad(MakeTransform(position, size), color, entityID);
    }

    void UIRenderer::DrawRect(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec4& tintColor, int entityID)
    {
        Renderer2D::OrderQuadAfterPendingText();
        Renderer2D::DrawQuad(MakeTransform(position, size), texture, kPictureTop, kPictureBottom, tintColor, entityID, EncodesForDisplay(texture));
    }

    void UIRenderer::DrawRect(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec2& uvMin, const glm::vec2& uvMax, const glm::vec4& tintColor, int entityID)
    {
        Renderer2D::OrderQuadAfterPendingText();
        Renderer2D::DrawQuad(MakeTransform(position, size), texture, uvMin, uvMax, tintColor, entityID, EncodesForDisplay(texture));
    }

    void UIRenderer::DrawNineSlice(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec4& borderInsets, const glm::vec4& tintColor, int entityID)
    {
        // borderInsets: x=left, y=right, z=top, w=bottom (in pixels)
        const f32 left = borderInsets.x;
        const f32 right = borderInsets.y;
        const f32 top = borderInsets.z;
        const f32 bottom = borderInsets.w;

        const f32 texW = static_cast<f32>(texture->GetWidth());
        const f32 texH = static_cast<f32>(texture->GetHeight());

        // UV boundaries
        const f32 uLeft = left / texW;
        const f32 uRight = 1.0f - (right / texW);
        // v points up: the picture's top edge is at 1.
        const f32 vTop = 1.0f - (top / texH);
        const f32 vBottom = bottom / texH;

        // Position boundaries
        const f32 x0 = position.x;
        const f32 x1 = position.x + left;
        const f32 x2 = position.x + size.x - right;
        const f32 y0 = position.y;
        const f32 y1 = position.y + top;
        const f32 y2 = position.y + size.y - bottom;

        // Helper to draw one slice
        auto drawSlice = [&texture, &tintColor, &entityID](f32 px, f32 py, f32 pw, f32 ph, const glm::vec2& uvMin, const glm::vec2& uvMax)
        {
            if (pw > 0.0f && ph > 0.0f)
            {
                Renderer2D::OrderQuadAfterPendingText();
                Renderer2D::DrawQuad(MakeTransform({ px, py }, { pw, ph }), texture, uvMin, uvMax, tintColor, entityID, EncodesForDisplay(texture));
            }
        };

        // Top-left, Top-center, Top-right
        drawSlice(x0, y0, left, top, { 0.0f, 1.0f }, { uLeft, vTop });
        drawSlice(x1, y0, x2 - x1, top, { uLeft, 1.0f }, { uRight, vTop });
        drawSlice(x2, y0, right, top, { uRight, 1.0f }, { 1.0f, vTop });

        // Middle-left, Center, Middle-right
        drawSlice(x0, y1, left, y2 - y1, { 0.0f, vTop }, { uLeft, vBottom });
        drawSlice(x1, y1, x2 - x1, y2 - y1, { uLeft, vTop }, { uRight, vBottom });
        drawSlice(x2, y1, right, y2 - y1, { uRight, vTop }, { 1.0f, vBottom });

        // Bottom-left, Bottom-center, Bottom-right
        drawSlice(x0, y2, left, bottom, { 0.0f, vBottom }, { uLeft, 0.0f });
        drawSlice(x1, y2, x2 - x1, bottom, { uLeft, vBottom }, { uRight, 0.0f });
        drawSlice(x2, y2, right, bottom, { uRight, vBottom }, { 1.0f, 0.0f });
    }

    void UIRenderer::DrawImage(const glm::vec2& position, const glm::vec2& size, const UIImageComponent& image, int entityID)
    {
        if (const int icon = UIIconAtlas::Find(image.m_IconName); icon >= 0)
        {
            UIShape shape;
            shape.Icon = icon;
            shape.Fill = image.m_Color;
            Renderer2D::DrawUIShape(position, size, shape, entityID);
            return;
        }
        if (image.m_Texture)
        {
            // Check if 9-slice borders are set
            if (image.m_BorderInsets.x > 0.0f || image.m_BorderInsets.y > 0.0f ||
                image.m_BorderInsets.z > 0.0f || image.m_BorderInsets.w > 0.0f)
            {
                DrawNineSlice(position, size, image.m_Texture, image.m_BorderInsets, image.m_Color, entityID);
            }
            else
            {
                DrawRect(position, size, image.m_Texture, image.m_Color, entityID);
            }
        }
        else
        {
            DrawRect(position, size, image.m_Color, entityID);
        }
    }

    void UIRenderer::DrawPanel(const glm::vec2& position, const glm::vec2& size, const UIPanelComponent& panel, int entityID, f32 canvasScale)
    {
        if (panel.m_BackgroundTexture && panel.m_TextureTile <= 0.0f)
        {
            DrawRect(position, size, panel.m_BackgroundTexture, panel.m_BackgroundColor, entityID);
            return;
        }
        if (panel.m_BackgroundColor.a > 0 || panel.m_BorderWidth > 0 || panel.m_ShadowColor.a > 0 || panel.m_Gradient)
            Renderer2D::DrawUIShape(position, size, UIShapes::Resolve(panel, canvasScale), entityID);
    }

    // Line width is delegated to Font::MeasureLine — that helper iterates UTF-8
    // codepoints (not bytes) and walks the font-fallback chain, matching the
    // glyph-emission path in Renderer2D::DrawString. The previous local helper
    // measured byte-by-byte and lacked fallback, so any non-ASCII line drifted
    // out of alignment.

    struct TextRun
    {
        const std::string& Value;
        const Ref<Font>& FontAsset;
        glm::vec4 Color;
        f32 PixelHeight;
        UITextAlignment Alignment = UITextAlignment::MiddleLeft;
        f32 Kerning = 0;
        f32 LineSpacing = 0;
        // Break lines at the cell's width.
        bool Wrap = false;
        // Editable text scrolls to the insertion point instead of truncating.
        const UIInputFieldComponent* Input = nullptr;
    };

    static void DrawTextBlock(const glm::vec2& position, const glm::vec2& size, const TextRun& text, int entityID, f32 canvasScale, bool fitCell)
    {
        OLO_PROFILE_FUNCTION();

        if (text.Value.empty())
        {
            return;
        }

        // Use default font as fallback when the component's font failed to load
        Ref<Font> fontAsset = text.FontAsset;
        if (!fontAsset)
        {
            fontAsset = Font::GetDefault();
        }
        if (!fontAsset)
        {
            return;
        }

        if (!fontAsset->GetSlugData())
        {
            return;
        }
        const auto metrics = UITextLayout::MetricsOf(*fontAsset);
        if (!metrics)
        {
            OLO_CORE_ERROR("UIRenderer::DrawUIText: invalid metrics in font {}", fontAsset->GetPath());
            return;
        }
        const f32 fsScale = metrics->FontScale;

        // Font size scaling: after fsScale normalization, the full ascender-to-descender
        // range is 1.0 local unit. Multiplying by fontSize gives fontSize pixels in the
        // screen-space ortho projection (1 unit = 1 pixel).
        //
        // The global accessibility text scale (issue #458) is applied at draw
        // time, and never written back to the component: the authored m_FontSize
        // stays author-intent, so changing the scale is lossless and scene data
        // never records a player's preference.
        //
        // UILayoutSystem resolves rects without consulting font size, so a scaled-up
        // label does NOT reflow its parent and can overflow the authored box. That is
        // deliberate — the alternative is clipping, and truncating a caption is
        // strictly worse for the reader this feature exists for than letting it
        // spill. A script that lays its widgets out sizes them from
        // UITextLayout::Measure, which answers at the size drawn here; m_WordWrap
        // breaks the lines at the rect's width.
        const f32 scale = text.PixelHeight;

        // Line height in local space (pre-transform) and screen space.
        // m_LineSpacing is added in pixels (post-scale) so small values like 2.0
        // translate directly to 2 extra pixels between lines.
        const f32 lineHeightLocal = metrics->LineHeight;
        const f32 lineSpacingScreen = text.LineSpacing * canvasScale;
        const f32 glyphLineHeight = lineHeightLocal * scale;
        const f32 lineHeightScreen = glyphLineHeight + lineSpacingScreen;
        const f32 ascenderScreen = metrics->Ascender * scale;
        Renderer2D::TextParams params;
        params.Color = text.Color;
        params.Kerning = text.Kerning;
        params.LineSpacing = text.LineSpacing;
        const auto measure = [&](std::string_view value)
        {
            return fontAsset->MeasureLine(value, fsScale, text.Kerning) * scale;
        };

        // Most control labels fit on one line. Keep the original string and
        // avoid building the multiline layout arrays for every visible row.
        if (text.Alignment == UITextAlignment::MiddleLeft && !text.Wrap && text.Value.find_first_of("\r\n") == std::string::npos)
        {
            const f32 baseline = position.y + (size.y - glyphLineHeight) * 0.5f + ascenderScreen;
            const f32 overflow = fitCell ? measure(text.Value) - size.x : 0.0f;
            if (overflow <= 0.0f)
            {
                Renderer2D::DrawString(text.Value, fontAsset, UITextLayout::GlyphTransform({ position.x, baseline }, scale), params, entityID);
                return;
            }
            if (text.Input)
            {
                // A prefix and ellipsis would hide every subsequent keystroke.
                // Shift the intact UTF-8 run and clip only the overflowing field.
                if (size.x >= 1.0f && size.y >= 1.0f)
                {
                    f32 shift = overflow;
                    if (text.Input->m_IsFocused)
                    {
                        const auto cursor = static_cast<sizet>(glm::max(text.Input->m_CursorPosition, 0));
                        const auto beforeCursor = std::string_view(text.Value).substr(0, cursor);
                        shift = glm::clamp(measure(beforeCursor) - size.x, 0.0f, overflow);
                    }
                    UIRenderer::PushClipRect(position, size);
                    Renderer2D::DrawString(text.Value, fontAsset, UITextLayout::GlyphTransform({ position.x - shift, baseline }, scale), params, entityID);
                    UIRenderer::PopClipRect();
                }
                return;
            }
        }

        // Split text into lines and measure each line's width
        TArray<FString> lines;
        TArray<f32> lineWidths;
        if (text.Wrap)
        {
            lines = UITextLayout::Wrap(text.Value, size.x, measure);
            for (const auto& line : lines)
                lineWidths.Add(measure(line.ToView()));
        }
        else
        {
            std::string_view sv(text.Value);
            sizet start = 0;
            while (start <= sv.size())
            {
                sizet end = sv.find('\n', start);
                if (end == std::string_view::npos)
                {
                    end = sv.size();
                }
                auto line = sv.substr(start, end - start);
                // Remove \r if present
                if (!line.empty() && line.back() == '\r')
                {
                    line = line.substr(0, line.size() - 1);
                }
                if (fitCell && (end < sv.size() || measure(line) > size.x))
                {
                    // Binary search UTF-8 prefixes. Use dots available in the
                    // built-in Latin-1 atlas, including for localized labels.
                    if (measure("...") > size.x)
                        return;
                    sizet lo = 0, hi = line.size();
                    std::string best = "...";
                    while (lo < hi)
                    {
                        const sizet mid = lo + (hi - lo + 1) / 2;
                        sizet cut = mid;
                        while (cut && cut < line.size() && (static_cast<u8>(line[cut]) & 0xC0u) == 0x80u)
                            --cut;
                        auto candidate = std::string(line.substr(0, cut)) + "...";
                        if (measure(candidate) <= size.x)
                        {
                            best = std::move(candidate);
                            lo = mid;
                        }
                        else
                            hi = mid - 1;
                    }
                    lines.Emplace(best);
                    lineWidths.Add(measure(best));
                    break;
                }
                lines.Emplace(line);
                lineWidths.Add(measure(line));
                start = end + 1;
            }
        }

        // Total height: N lines × lineHeightScreen minus the trailing spacing after the last line
        const f32 totalHeight = static_cast<f32>(lines.Num()) * lineHeightScreen - lineSpacingScreen;

        // Compute vertical start of text block
        f32 blockY = position.y;
        using enum UITextAlignment;
        switch (text.Alignment)
        {
            case MiddleLeft:
            case MiddleCenter:
            case MiddleRight:
                blockY += (size.y - totalHeight) * 0.5f;
                break;
            case BottomLeft:
            case BottomCenter:
            case BottomRight:
                blockY += size.y - totalHeight;
                break;
            default:
                break; // Top: starts at position.y
        }

        const bool isCenter = text.Alignment == TopCenter || text.Alignment == MiddleCenter || text.Alignment == BottomCenter;
        const bool isRight = text.Alignment == TopRight || text.Alignment == MiddleRight || text.Alignment == BottomRight;

        for (sizet i = 0; i < lines.Num(); ++i)
        {
            if (lines[i].IsEmpty())
            {
                continue; // Skip empty lines (vertical space is still accounted for by blockY + i * lineHeight)
            }

            f32 lineX = position.x;
            if (isCenter)
            {
                lineX += (size.x - lineWidths[i]) * 0.5f;
            }
            else if (isRight)
            {
                lineX += size.x - lineWidths[i];
            }
            else
            {
                // No additional handling required.
            }

            const f32 lineY = blockY + static_cast<f32>(i) * lineHeightScreen + ascenderScreen;

            Renderer2D::DrawString(lines[i].ToStdString(), fontAsset, UITextLayout::GlyphTransform({ lineX, lineY }, scale), params, entityID);
        }
    }

    void UIRenderer::DrawUIText(const glm::vec2& position, const glm::vec2& size, const UITextComponent& text, int entityID, f32 canvasScale, bool fitCell)
    {
        const f32 scale = Accessibility::ResolveFontSize(text.m_FontSize) * canvasScale;
        DrawTextBlock(position, size, { text.m_Text, text.m_FontAsset, text.m_Color, scale, text.m_Alignment, text.m_Kerning, text.m_LineSpacing, text.m_WordWrap }, entityID, canvasScale, fitCell);
    }

    void UIRenderer::DrawButton(const glm::vec2& position, const glm::vec2& size, const UIButtonComponent& button, int entityID, f32 canvasScale)
    {
        auto shape = UIShapes::Resolve(button, canvasScale);
        // A thick plate goes down when it is pressed.
        const bool pressed = button.m_Interactable && button.m_State == UIButtonState::Pressed;
        const glm::vec2 sunk{ position.x, position.y + (pressed ? std::exchange(shape.Depth, 0.0f) : 0.0f) };
        Renderer2D::DrawUIShape(sunk, size, shape, entityID);
    }

    void UIRenderer::DrawSlider(const glm::vec2& position, const glm::vec2& size, const UISliderComponent& slider, int entityID)
    {
        // Background track
        DrawRect(position, size, slider.m_BackgroundColor, entityID);

        // Calculate normalized value
        const f32 range = slider.m_MaxValue - slider.m_MinValue;
        const f32 normalizedValue = (range > 0.0f) ? (slider.m_Value - slider.m_MinValue) / range : 0.0f;
        const f32 clamped = glm::clamp(normalizedValue, 0.0f, 1.0f);

        // Fill area
        glm::vec2 fillPos = position;
        glm::vec2 fillSize = size;
        switch (slider.m_Direction)
        {
            case UISliderDirection::LeftToRight:
                fillSize.x *= clamped;
                break;
            case UISliderDirection::RightToLeft:
                fillPos.x += size.x * (1.0f - clamped);
                fillSize.x *= clamped;
                break;
            case UISliderDirection::TopToBottom:
                fillSize.y *= clamped;
                break;
            case UISliderDirection::BottomToTop:
                fillPos.y += size.y * (1.0f - clamped);
                fillSize.y *= clamped;
                break;
        }
        if (fillSize.x > 0.0f && fillSize.y > 0.0f)
        {
            DrawRect(fillPos, fillSize, slider.m_FillColor, entityID);
        }

        // Handle (small square at the fill edge)
        const f32 handleSize = glm::min(size.x, size.y) * 0.8f;
        glm::vec2 handlePos;
        switch (slider.m_Direction)
        {
            case UISliderDirection::LeftToRight:
                handlePos = { fillPos.x + fillSize.x - handleSize * 0.5f, position.y + (size.y - handleSize) * 0.5f };
                break;
            case UISliderDirection::RightToLeft:
                handlePos = { fillPos.x - handleSize * 0.5f, position.y + (size.y - handleSize) * 0.5f };
                break;
            case UISliderDirection::TopToBottom:
                handlePos = { position.x + (size.x - handleSize) * 0.5f, fillPos.y + fillSize.y - handleSize * 0.5f };
                break;
            case UISliderDirection::BottomToTop:
                handlePos = { position.x + (size.x - handleSize) * 0.5f, fillPos.y - handleSize * 0.5f };
                break;
        }
        DrawRect(handlePos, { handleSize, handleSize }, slider.m_HandleColor, entityID);
    }

    void UIRenderer::DrawCheckbox(const glm::vec2& position, const glm::vec2& size, const UICheckboxComponent& checkbox, int entityID)
    {
        // Box background
        const glm::vec4& bgColor = checkbox.m_IsChecked ? checkbox.m_CheckedColor : checkbox.m_UncheckedColor;
        DrawRect(position, size, bgColor, entityID);

        // Checkmark (inner rect when checked)
        if (checkbox.m_IsChecked)
        {
            const f32 inset = glm::min(size.x, size.y) * 0.2f;
            DrawRect(
                { position.x + inset, position.y + inset },
                { size.x - 2.0f * inset, size.y - 2.0f * inset },
                checkbox.m_CheckmarkColor, entityID);
        }
    }

    void UIRenderer::DrawProgressBar(const glm::vec2& position, const glm::vec2& size, const UIProgressBarComponent& progressBar, int entityID, f32 canvasScale)
    {
        UIShapes::DrawBar(position, size, progressBar, entityID, canvasScale);
    }

    void UIRenderer::DrawInputField(const glm::vec2& position, const glm::vec2& size, const UIInputFieldComponent& inputField, int entityID, f32 canvasScale)
    {
        // Background
        glm::vec4 bgColor = inputField.m_BackgroundColor;
        if (inputField.m_IsFocused)
        {
            bgColor = bgColor * 1.2f; // Brighten when focused
            bgColor.a = inputField.m_BackgroundColor.a;
        }
        DrawRect(position, size, bgColor, entityID);

        // Text or placeholder. Global accessibility text scale applied at draw
        // time (issue #458) — see DrawUIText for why it is not written back.
        const f32 scale = Accessibility::ResolveFontSize(inputField.m_FontSize) * canvasScale;
        const f32 padding = 4.0f * canvasScale;
        const bool empty = inputField.m_Text.empty();
        const auto& value = empty ? inputField.m_Placeholder : inputField.m_Text;
        const auto color = empty ? inputField.m_PlaceholderColor : inputField.m_TextColor;
        DrawTextBlock({ position.x + padding, position.y }, { size.x - 2 * padding, size.y },
                      { .Value = value, .FontAsset = inputField.m_FontAsset, .Color = color, .PixelHeight = scale, .Input = empty ? nullptr : &inputField },
                      entityID, canvasScale, true);
    }

    void UIRenderer::DrawScrollView(const glm::vec2& position, const glm::vec2& size, const UIScrollViewComponent& scrollView, int entityID, f32 canvasScale)
    {
        // Background
        DrawRect(position, size, scrollView.m_ScrollbarTrackColor, entityID);

        // Scroll position and content size are canvas units; position and size are
        // pixels. Ratios are taken in canvas units, bar metrics scale to pixels.
        const f32 scale = glm::max(canvasScale, 1e-6f);
        const glm::vec2 viewUnits = size / scale;

        // Vertical scrollbar
        if (scrollView.m_ShowVerticalScrollbar && scrollView.m_ContentSize.y > viewUnits.y)
        {
            const f32 scrollbarWidth = 8.0f * scale;
            const f32 viewRatio = viewUnits.y / scrollView.m_ContentSize.y;
            const f32 scrollbarHeight = glm::max(size.y * viewRatio, 20.0f * scale);
            const f32 maxScroll = scrollView.m_ContentSize.y - viewUnits.y;
            const f32 scrollRatio = (maxScroll > 0.0f) ? glm::clamp(scrollView.m_ScrollPosition.y / maxScroll, 0.0f, 1.0f) : 0.0f;
            const f32 scrollbarY = position.y + scrollRatio * (size.y - scrollbarHeight);

            // Track
            DrawRect({ position.x + size.x - scrollbarWidth, position.y }, { scrollbarWidth, size.y }, scrollView.m_ScrollbarTrackColor, entityID);
            // Thumb
            DrawRect({ position.x + size.x - scrollbarWidth, scrollbarY }, { scrollbarWidth, scrollbarHeight }, scrollView.m_ScrollbarColor, entityID);
        }

        // Horizontal scrollbar
        if (scrollView.m_ShowHorizontalScrollbar && scrollView.m_ContentSize.x > viewUnits.x)
        {
            const f32 scrollbarHeight = 8.0f * scale;
            const f32 viewRatio = viewUnits.x / scrollView.m_ContentSize.x;
            const f32 scrollbarWidth = glm::max(size.x * viewRatio, 20.0f * scale);
            const f32 maxScroll = scrollView.m_ContentSize.x - viewUnits.x;
            const f32 scrollRatio = (maxScroll > 0.0f) ? glm::clamp(scrollView.m_ScrollPosition.x / maxScroll, 0.0f, 1.0f) : 0.0f;
            const f32 scrollbarX = position.x + scrollRatio * (size.x - scrollbarWidth);

            // Track
            DrawRect({ position.x, position.y + size.y - scrollbarHeight }, { size.x, scrollbarHeight }, scrollView.m_ScrollbarTrackColor, entityID);
            // Thumb
            DrawRect({ scrollbarX, position.y + size.y - scrollbarHeight }, { scrollbarWidth, scrollbarHeight }, scrollView.m_ScrollbarColor, entityID);
        }
    }

    void UIRenderer::DrawDropdownBody(const glm::vec2& position, const glm::vec2& size, const UIDropdownComponent& dropdown, int entityID, f32 canvasScale)
    {
        // Main dropdown background
        DrawRect(position, size, dropdown.m_BackgroundColor, entityID);

        // Reserve the arrow and its padding when fitting the selected label.
        const f32 arrowSize = size.y * 0.4f;
        const f32 padding = 4.0f * canvasScale;
        if (dropdown.m_SelectedIndex >= 0 && dropdown.m_SelectedIndex < static_cast<i32>(dropdown.m_Options.Num()))
        {
            const f32 scale = Accessibility::ResolveFontSize(dropdown.m_FontSize) * canvasScale;
            const auto& label = dropdown.m_Options[static_cast<sizet>(dropdown.m_SelectedIndex)].m_Label;
            DrawTextBlock({ position.x + padding, position.y }, { size.x - arrowSize - 3 * padding, size.y },
                          { label.ToStdString(), dropdown.m_FontAsset, dropdown.m_TextColor, scale }, entityID, canvasScale, true);
        }

        // Arrow indicator
        const glm::vec2 arrowPos = { position.x + size.x - arrowSize - padding, position.y + (size.y - arrowSize) * 0.5f };
        DrawRect(arrowPos, { arrowSize, arrowSize }, dropdown.m_TextColor, entityID);
    }

    void UIRenderer::DrawDropdownPopup(const glm::vec2& position, const glm::vec2& size, const UIDropdownComponent& dropdown, int entityID, f32 canvasScale)
    {
        if (dropdown.m_IsOpen && !dropdown.m_Options.IsEmpty())
        {
            // Hoisted: dropdown.m_FontSize does not change across options, so
            // resolving the scale per option was redundant work in the loop.
            const f32 optionScale = Accessibility::ResolveFontSize(dropdown.m_FontSize) * canvasScale;
            const f32 padding = 4.0f * canvasScale;
            const f32 itemHeight = glm::max(dropdown.m_ItemHeight * canvasScale, 1.0f);
            const f32 listHeight = static_cast<f32>(dropdown.m_Options.Num()) * itemHeight;
            const glm::vec2 listPos = { position.x, position.y + size.y };

            DrawRect(listPos, { size.x, listHeight }, dropdown.m_BackgroundColor, entityID);

            for (sizet i = 0; i < dropdown.m_Options.Num(); ++i)
            {
                const f32 itemY = listPos.y + static_cast<f32>(i) * itemHeight;

                if (static_cast<i32>(i) == dropdown.m_HoveredIndex)
                {
                    DrawRect({ listPos.x, itemY }, { size.x, itemHeight }, dropdown.m_HighlightColor, entityID);
                }

                DrawTextBlock({ listPos.x + padding, itemY }, { size.x - 2 * padding, itemHeight },
                              { dropdown.m_Options[i].m_Label.ToStdString(), dropdown.m_FontAsset, dropdown.m_TextColor, optionScale }, entityID, canvasScale, true);
            }
        }
    }

    void UIRenderer::DrawToggle(const glm::vec2& position, const glm::vec2& size, const UIToggleComponent& toggle, int entityID)
    {
        // Track background (pill shape approximated by a rect)
        const glm::vec4& trackColor = toggle.m_IsOn ? toggle.m_OnColor : toggle.m_OffColor;
        DrawRect(position, size, trackColor, entityID);

        // Knob
        const f32 knobSize = glm::min(size.x * 0.5f, size.y * 0.9f);
        const f32 knobY = position.y + (size.y - knobSize) * 0.5f;
        const f32 knobX = toggle.m_IsOn
                              ? position.x + size.x - knobSize - (size.y - knobSize) * 0.5f
                              : position.x + (size.y - knobSize) * 0.5f;

        DrawRect({ knobX, knobY }, { knobSize, knobSize }, toggle.m_KnobColor, entityID);
    }
} // namespace OloEngine
