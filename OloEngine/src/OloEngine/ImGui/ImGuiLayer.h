#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Layer.h"

#include "OloEngine/Events/ApplicationEvent.h"
#include "OloEngine/Events/KeyEvent.h"
#include "OloEngine/Events/MouseEvent.h"

namespace OloEngine
{
    class Framebuffer;
    class Texture2D;

    class ImGuiLayer : public Layer
    {
      public:
        ImGuiLayer();
        ~ImGuiLayer() override = default;

        void OnAttach() override;
        void OnDetach() override;
        void OnEvent(Event& e) override;

        static void Begin();
        static void End();

        // The ImTextureID for an ImGui::Image of an engine render target /
        // texture, backend-neutral (#691). On GL this is the raw GL
        // texture name (what call sites always passed); on Vulkan it is an
        // imgui_impl_vulkan descriptor set minted and cached by
        // VulkanImGuiBackend. Returns 0 when no binding can be produced —
        // callers MUST skip the ImGui::Image draw on 0 (the Vulkan backend
        // crashes binding a null descriptor set; GL merely sampled black).
        [[nodiscard]] static u64 GetFramebufferTextureID(const Framebuffer& framebuffer, u32 attachmentIndex);
        [[nodiscard]] static u64 GetTextureID(const Texture2D& texture);

        // The uv pair for an ImGui::Image of a RENDER TARGET (#691,
        // ADR 0011 amendment (85)): every off-screen target has ONE row order
        // per backend — bottom-up on GL (flip V), top-down on Vulkan
        // (identity) — so this is the single predicate every panel drawing a
        // rendered image shares; hand-rolled uv flips are how four consumers
        // drifted wrong under Vulkan. NOT for file-loaded textures (icons):
        // those are uploaded pre-flipped by the stbi loader and take the
        // fixed GL-convention pair {0,1}/{1,0} on both backends.
        [[nodiscard]] static bool RenderTargetRowsAreBottomUp();

        void BlockEvents(bool const block)
        {
            m_BlockEvents = block;
        }

        static void SetDarkThemeColors();

        // Tell ImGui which of its platform viewports the mouse is over, overriding
        // what the GLFW backend measured this frame; 0 clears it. For synthetic input
        // (olo_input_inject, issue #607): with multi-viewport on, the backend reports
        // the viewport the PHYSICAL mouse hovers, which is none while an agent drives
        // the editor, so ImGui would never hit-test a panel floating in its own OS
        // window. Applied after the backend's NewFrame so it is the last word.
        static void SetMouseViewportOverride(u32 viewportId);

        // Tell ImGui to leave the system's pointer alone. Its GLFW backend otherwise puts its own
        // shape on, and shows a pointer the game hid (CursorMode::Hidden), in every NewFrame; only a
        // locked one it leaves by itself. Begin calls it, before the backend's NewFrame.
        static void LeavePointerToGame(bool leave);

      private:
        bool m_BlockEvents = true;
    };
} // namespace OloEngine
