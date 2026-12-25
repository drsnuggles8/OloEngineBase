#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"

#include <glm/glm.hpp>

#include <string>

namespace OloEngine
{
    struct UIImageComponent;
    struct UIPanelComponent;
    struct UITextComponent;
    struct UIButtonComponent;
    struct UISliderComponent;
    struct UICheckboxComponent;
    struct UIProgressBarComponent;
    struct UIInputFieldComponent;
    struct UIScrollViewComponent;
    struct UIDropdownComponent;
    struct UIToggleComponent;

    class UIRenderer
    {
      public:
        // Begin a UI render pass with the given orthographic projection
        static void BeginScene(const glm::mat4& projection);
        static void EndScene();

        // Scissor clipping
        static void PushClipRect(const glm::vec2& position, const glm::vec2& size);
        static void PopClipRect();

        // Draw a solid-color rect at pixel coordinates
        static void DrawRect(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color, int entityID = -1);

        // Draw a picture at pixel coordinates: upright, and in the file's own colours
        static void DrawRect(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec4& tintColor = glm::vec4(1.0f), int entityID = -1);

        // Draw a textured rect with explicit texture coordinates at its top left and bottom right. A file
        // is loaded with its bottom row first, so { 0, 1 } to { 1, 0 } is the whole picture upright;
        // pixels that were uploaded top row first (video frames) take { 0, 0 } to { 1, 1 }.
        static void DrawRect(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec2& uvMin, const glm::vec2& uvMax, const glm::vec4& tintColor = glm::vec4(1.0f), int entityID = -1);

        // 9-slice: draws a texture with fixed-size borders and stretched center
        static void DrawNineSlice(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const glm::vec4& borderInsets, const glm::vec4& tintColor = glm::vec4(1.0f), int entityID = -1);

        // Widget draw helpers
        static void DrawImage(const glm::vec2& position, const glm::vec2& size, const UIImageComponent& image, int entityID = -1);
        static void DrawPanel(const glm::vec2& position, const glm::vec2& size, const UIPanelComponent& panel, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawUIText(const glm::vec2& position, const glm::vec2& size, const UITextComponent& text, int entityID = -1, f32 canvasScale = 1.0f, bool fitCell = false);
        static void DrawButton(const glm::vec2& position, const glm::vec2& size, const UIButtonComponent& button, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawSlider(const glm::vec2& position, const glm::vec2& size, const UISliderComponent& slider, int entityID = -1);
        static void DrawCheckbox(const glm::vec2& position, const glm::vec2& size, const UICheckboxComponent& checkbox, int entityID = -1);
        static void DrawProgressBar(const glm::vec2& position, const glm::vec2& size, const UIProgressBarComponent& progressBar, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawInputField(const glm::vec2& position, const glm::vec2& size, const UIInputFieldComponent& inputField, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawScrollView(const glm::vec2& position, const glm::vec2& size, const UIScrollViewComponent& scrollView, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawDropdownBody(const glm::vec2& position, const glm::vec2& size, const UIDropdownComponent& dropdown, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawDropdownPopup(const glm::vec2& position, const glm::vec2& size, const UIDropdownComponent& dropdown, int entityID = -1, f32 canvasScale = 1.0f);
        static void DrawDropdown(const glm::vec2& position, const glm::vec2& size, const UIDropdownComponent& dropdown, int entityID = -1, f32 canvasScale = 1.0f)
        {
            DrawDropdownBody(position, size, dropdown, entityID, canvasScale);
            DrawDropdownPopup(position, size, dropdown, entityID, canvasScale);
        }
        static void DrawToggle(const glm::vec2& position, const glm::vec2& size, const UIToggleComponent& toggle, int entityID = -1);
    };
} // namespace OloEngine
